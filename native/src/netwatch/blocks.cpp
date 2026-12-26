// Domain: network-watch
#include "netwatch/blocks.hpp"

#include "common/iso_datetime.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <stdexcept>

namespace excubitor::netwatch {
namespace {

using lapilli::Json;
using lapilli::text::ascii_lower;
using lapilli::text::js_trim;

constexpr std::chrono::seconds kReconcileEvery{30};
constexpr std::chrono::seconds kStatusEvery{15};
/** The task runs every minute. */
constexpr long long kStaleAfterMs = 3 * 60000;
constexpr std::size_t kLongestPath = 260;

/** Everything, loopback, the LAN, Tailscale's range, link-local and multicast. */
constexpr const char* kProtectedRanges[] = {
    "0.0.0.0/8",  "10.0.0.0/8", "100.64.0.0/10", "127.0.0.0/8", "169.254.0.0/16", "172.16.0.0/12", "192.168.0.0/16",   "224.0.0.0/4",
    "255.255.255.255/32", "::/128", "::1/128", "fc00::/7", "fe80::/10", "ff00::/8", "::ffff:0:0/96"};
/** Without these DNS, signing in or Tailscale stops. */
constexpr const char* kProtectedPrograms[] = {"svchost.exe", "lsass.exe", "services.exe",  "wininit.exe",    "csrss.exe",
                                              "smss.exe",    "system",    "tailscale.exe", "tailscaled.exe", "tailscale-ipn.exe"};

/** path.win32.normalize of an absolute path without "..": one kind of separator, none twice, no ".". */
std::string normalized_path(std::string path) {
    std::replace(path.begin(), path.end(), '/', '\\');
    std::string out;
    for (const auto& part : lapilli::text::split(path, '\\')) {
        if (part.empty() || part == ".") continue;
        out += (out.empty() ? "" : "\\") + part;
    }
    return out;
}

BlockTarget refused(std::string why) { return {{}, std::move(why)}; }

BlockTarget address_target(const std::string& value, const Protection& protection) {
    const auto range = parse_cidr(value);
    if (!range) return refused("アドレス (IPv4 / IPv6、 /prefix 可) として読めない");
    const int widest = range->family == 4 ? 8 : 32;
    if (range->prefix < widest) return refused("範囲が広すぎる (IPv" + std::to_string(range->family) + " は /" + std::to_string(widest) + " 以上)");
    for (const auto& kept : protection.ranges) {
        if (overlaps(*range, kept)) return refused("守る範囲 " + kept.text + " と重なる");
    }
    return {range->text, {}};
}

BlockTarget program_target(const std::string& value, const Protection& protection) {
    const std::string path = js_trim(value);
    if (path.empty() || lapilli::text::js_length(path) > kLongestPath) return refused("パスの長さが不正");
    const char drive = path[0];
    const bool absolute = path.size() > 2 && ((drive >= 'A' && drive <= 'Z') || (drive >= 'a' && drive <= 'z')) && path[1] == ':' && path[2] == '\\';
    const bool plain = std::all_of(path.begin(), path.end(), [](char c) {
        return static_cast<unsigned char>(c) >= 0x20 && std::string_view("*?\"<>|%").find(c) == std::string_view::npos;
    });
    // No network paths, relative ones, wildcards or environment variables.
    if (!absolute || !plain) return refused("ドライブ文字から始まる絶対パス (C:\\...\\x.exe) で指定する");
    std::string slashes = path;
    std::replace(slashes.begin(), slashes.end(), '/', '\\');
    if (("\\" + slashes + "\\").find("\\..\\") != std::string::npos) return refused(".. を含むパスは受けない");
    const std::string normalized = normalized_path(path);
    const std::string lower = ascii_lower(normalized);
    if (!lower.ends_with(".exe")) return refused(".exe を指定する");
    const std::string name = lower.substr(lower.rfind('\\') + 1);
    if (protection.programs.contains(name)) return refused("守るプログラム " + name + " は止めない");
    if (protection.program_paths.contains(lower)) return refused("Excubitor 自身が使うプログラムは止めない");
    return {normalized, {}};
}

std::vector<std::string> texts(const Json& list) {
    std::vector<std::string> out;
    for (const Json& item : list) out.push_back(item.get<std::string>());
    return out;
}

SyncStatus sync_error(std::string reason) {
    SyncStatus out;
    out.state = "error";
    out.reason = std::move(reason);
    return out;
}

EntryFileFormat block_format() {
    EntryFileFormat format;
    format.format = "excubitor-netwatch-blocks";
    format.list_key = "blocks";
    format.value_key = "value";
    format.kinds = {"address", "program"};
    format.file_name = "遮断ファイル";
    format.duplicate = "同じ対象の遮断が期限内にある";
    format.subject = "遮断は";
    format.missing = "その遮断は無い";
    return format;
}

} // namespace

Protection build_protection(const std::vector<std::string>& extra_ranges, const std::vector<std::string>& extra_programs,
                            const std::vector<std::string>& own_programs) {
    Protection out;
    for (const char* text : kProtectedRanges) out.ranges.push_back(*parse_cidr(text));
    for (const auto& text : extra_ranges) {
        const auto range = parse_cidr(text);
        if (!range) throw std::runtime_error("netwatch.block.protected_addresses: アドレスとして読めない: " + text);
        out.ranges.push_back(*range);
    }
    for (const char* name : kProtectedPrograms) out.programs.insert(name);
    for (const auto& name : extra_programs) out.programs.insert(ascii_lower(js_trim(name)));
    for (const auto& path : own_programs) out.program_paths.insert(ascii_lower(normalized_path(path)));
    return out;
}

BlockTarget check_block_target(const std::string& kind, const std::string& value, const Protection& protection) {
    return kind == "address" ? address_target(value, protection) : program_target(value, protection);
}

SyncStatus read_sync_status(const std::optional<std::string>& text, long long now_ms, long long stale_after_ms) {
    SyncStatus out;
    if (!text) {
        out.state = "missing";
        out.reason = "同期タスクの状態ファイルが無い (未導入か、 まだ動いていない)";
        return out;
    }
    std::string why = "形が違う";
    const bool marked = text->starts_with("\xef\xbb\xbf");
    const auto document = lapilli::json::try_parse(std::string_view(*text).substr(marked ? 3 : 0), {}, &why);
    const auto unreadable = [&why] { return sync_error("状態ファイルを読めない: " + why); };
    if (!document) return unreadable();
    out.synced_at_ms = parse_iso_datetime(fields::text_or_empty(*document, "synced_at"));
    const Json* applied = fields::member(*document, "applied");
    const Json* rejected = fields::member(*document, "rejected");
    if (fields::text_or_empty(*document, "format") != "excubitor-netwatch-firewall-status" || fields::number(*document, "version") != 1.0 ||
        !out.synced_at_ms || applied == nullptr || !applied->is_array() || rejected == nullptr || !rejected->is_array()) {
        return unreadable();
    }
    for (const Json& id : *applied) {
        if (!id.is_string()) return unreadable();
        out.applied.insert(id.get<std::string>());
    }
    for (const Json& item : *rejected) {
        const auto id = fields::text(item, "id");
        const auto reason = fields::text(item, "reason");
        if (!id || !reason) return unreadable();
        out.rejected[*id] = *reason;
    }
    out.state = "ok";
    if (const std::string error = fields::text_or_empty(*document, "error"); !error.empty()) {
        out.state = "error";
        out.reason = error;
    } else if (now_ms - *out.synced_at_ms > stale_after_ms) {
        out.state = "stale";
        out.reason = "同期タスクがしばらく動いていない";
    }
    return out;
}

Enforcement enforcement_of(const std::string& id, const std::optional<SyncStatus>& sync) {
    if (!sync) return {};
    if (const auto found = sync->rejected.find(id); found != sync->rejected.end()) return {"rejected", found->second};
    return {sync->applied.contains(id) ? "applied" : "pending", std::nullopt};
}

Blocks::Blocks(BlockOptions options)
    : options_(std::move(options)),
      entries_(block_format(), options_.entries),
      reconcile_task_({[this] { reconcile(); }, [] { return kReconcileEvery; },
                       [this](const std::string& error) { options_.log(40, "netwatch block: expiry write failed", Json{{"err", error}}); }}),
      status_task_({[this] { refresh_status(); }, [] { return kStatusEvery; }, [](const std::string&) {}, std::chrono::seconds(1)}) {}

void Blocks::start() {
    reconcile_task_.start();
    status_task_.start();
}

void Blocks::stop() {
    reconcile_task_.stop();
    status_task_.stop();
}

Blocks::Settings Blocks::resolve(const Json& config) const {
    if (!config.at("enabled").get<bool>()) throw std::invalid_argument("netwatch.block.enabled=false");
    if (!options_.windows) throw std::invalid_argument("遮断は Windows ファイアウォールだけ (Windows 以外は使えない)");
    Settings out;
    std::string status_file = js_trim(config.at("status_file").get<std::string>());
    if (status_file.empty()) {
        const std::string data = js_trim(options_.env->get("ProgramData").value_or(""));
        if (data.empty()) throw std::invalid_argument("ProgramData の環境変数が無く、 同期タスクの状態ファイルの場所が決まらない");
        // scripts/install-netwatch-firewall.ps1 names the same place.
        status_file = node_path::join(data, "Excubitor/netwatch-firewall/status.json");
    }
    const auto default_minutes = config.at("default_ttl_min").get<long long>();
    const auto most_minutes = config.at("max_ttl_min").get<long long>();
    if (default_minutes > most_minutes) throw std::runtime_error("netwatch.block.default_ttl_min が max_ttl_min より大きい");
    out.file = node_path::resolve(options_.root, config.at("file").get<std::string>());
    out.status_file = node_path::resolve(options_.root, status_file);
    out.most = config.at("max_entries").get<std::size_t>();
    out.default_ttl_ms = default_minutes * 60000;
    out.max_ttl_ms = most_minutes * 60000;
    out.protection = build_protection(texts(config.at("protected_addresses")), texts(config.at("protected_programs")), options_.own_programs);
    return out;
}

void Blocks::reconcile() {
    std::optional<Settings> next;
    std::string reason;
    try {
        next = resolve(options_.catalog().at("netwatch").at("block"));
    } catch (const std::invalid_argument& error) {
        reason = error.what();
    } catch (const std::exception& error) {
        reason = std::string("設定が不正: ") + error.what();
    }
    const auto file = next ? std::optional(next->file) : std::nullopt;
    // Read before the settings count: nothing is added to a file that was not read yet.
    if (file) entries_.use(*file);
    {
        std::lock_guard lock(mutex_);
        settings_ = std::move(next);
        disabled_reason_ = reason;
    }
    if (file) entries_.expire();
}

void Blocks::refresh_status() {
    std::string file;
    {
        std::lock_guard lock(mutex_);
        if (!settings_) {
            sync_.reset();
            return;
        }
        file = settings_->status_file;
    }
    SyncStatus sync;
    try {
        sync = read_sync_status(read_small_file(file), options_.entries.now_ms(), kStaleAfterMs);
    } catch (const std::exception& error) {
        sync = sync_error(std::string("状態ファイルを読めない: ") + error.what());
    }
    std::lock_guard lock(mutex_);
    sync_ = std::move(sync);
}

std::optional<Blocks::Settings> Blocks::settings(std::optional<std::string>& reason) const {
    std::lock_guard lock(mutex_);
    if (!settings_) reason = disabled_reason_;
    return settings_;
}

Blocks::Overview Blocks::overview() const {
    Overview out;
    const bool enabled = settings(out.reason).has_value();
    const auto failure = entries_.failure();
    out.state = !enabled ? "disabled" : failure ? "failed" : "ok";
    if (enabled) out.reason = failure;
    out.blocks = entries_.list();
    std::lock_guard lock(mutex_);
    out.sync = sync_;
    return out;
}

EntryChange Blocks::add(const std::string& kind, const std::string& value, const std::string& reason, std::optional<double> ttl_minutes,
                        const std::string& actor) {
    std::optional<std::string> why;
    const auto now = settings(why);
    if (!now) return {std::nullopt, 503, why.value_or("遮断は無効"), std::nullopt};
    if (const auto failure = entries_.failure()) return {std::nullopt, 503, *failure, std::nullopt};
    const double ttl_ms = ttl_minutes ? *ttl_minutes * 60000 : static_cast<double>(now->default_ttl_ms);
    if (ttl_ms <= 0 || ttl_ms > static_cast<double>(now->max_ttl_ms)) {
        return {std::nullopt, 400, "ttl_minutes は 1〜" + std::to_string(now->max_ttl_ms / 60000) + " の整数", std::nullopt};
    }
    const BlockTarget target = check_block_target(kind, value, now->protection);
    if (!target.refusal.empty()) return {std::nullopt, 400, target.refusal, std::nullopt};
    TimedEntry entry;
    entry.kind = kind;
    entry.value = target.value;
    entry.reason = reason;
    entry.created_by = actor;
    return entries_.add(std::move(entry), static_cast<long long>(ttl_ms), now->most);
}

EntryChange Blocks::remove(const std::string& id) {
    std::optional<std::string> why;
    if (!settings(why)) return {std::nullopt, 503, why.value_or("遮断は無効"), std::nullopt};
    return entries_.remove(id);
}

} // namespace excubitor::netwatch
