// Domain: intrusion
// @spec Security defense and daily reporting
#include "security_defense/inventory.hpp"

#include "common/iso_datetime.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/number_text.hpp"
#include "secrets/config_paths.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <regex>
#include <stdexcept>
#include <system_error>
#include <tuple>

#ifndef _WIN32
#include <cerrno>
#include <sys/stat.h>
#endif

namespace excubitor::security_defense {
namespace {

namespace stdfs = std::filesystem;
using lapilli::crypto::sha256_hex;

constexpr int kMostVisited = 4000;
constexpr int kMostDepth = 3;
constexpr std::size_t kMostChildren = 500;
constexpr std::uintmax_t kMostBytes = 4u << 20;

/** What tells two states of a file apart, and the mode and owner as Node's stat gives them. */
struct Stamp {
    long long mode = 0;
    long long uid = 0;
    long long gid = 0;
    std::uintmax_t size = 0;
    long long changed = 0;
    unsigned long long inode = 0;
    unsigned long long device = 0;
    bool operator==(const Stamp&) const = default;
};

#ifdef _WIN32
Stamp stamp_of(const stdfs::path& path) {
    // Node knows only "may be written" here.
    const bool writable = (stdfs::symlink_status(path).permissions() & stdfs::perms::owner_write) != stdfs::perms::none;
    Stamp out;
    out.mode = writable ? 0100666 : 0100444;
    out.size = stdfs::file_size(path);
    out.changed = stdfs::last_write_time(path).time_since_epoch().count();
    return out;
}
#else
Stamp stamp_of(const stdfs::path& path) {
    struct stat info {};
    if (::lstat(path.c_str(), &info) != 0) throw std::system_error(errno, std::generic_category());
#ifdef __APPLE__
    const auto& changed = info.st_mtimespec;
#else
    const auto& changed = info.st_mtim;
#endif
    return {static_cast<long long>(info.st_mode), static_cast<long long>(info.st_uid), static_cast<long long>(info.st_gid), static_cast<std::uintmax_t>(info.st_size),
            static_cast<long long>(changed.tv_sec) * 1000000000LL + changed.tv_nsec, static_cast<unsigned long long>(info.st_ino),
            static_cast<unsigned long long>(info.st_dev)};
}
#endif

bool is_link(stdfs::file_type type) {
#ifdef _WIN32
    if (type == stdfs::file_type::junction) return true;
#endif
    return type == stdfs::file_type::symlink;
}

class Walk {
public:
    FileInventory found;

    void visit(const std::string& path, int depth) {
        if (++visited_ > kMostVisited) {
            ++found.errors;
            return;
        }
        try {
            look(path, depth);
        } catch (const std::exception&) {
            ++found.errors;
        }
    }

private:
    void add(const std::string& path, const std::string& hash) { found.entries.push_back({sha256_hex(path), hash, path}); }

    void look(const std::string& path, int depth) {
        const stdfs::path file = lapilli::fs::from_utf8(path);
        const stdfs::file_type type = stdfs::symlink_status(file).type();
        if (type == stdfs::file_type::not_found) {
            add(path, "absent");
        } else if (is_link(type)) {
            add(path, sha256_hex("symlink:" + lapilli::fs::to_utf8(stdfs::read_symlink(file))));
        } else if (type == stdfs::file_type::directory) {
            look_into(path, file, depth);
        } else if (type == stdfs::file_type::regular) {
            const Stamp before = stamp_of(file);
            const auto content = before.size <= kMostBytes ? lapilli::fs::read_file(file, kMostBytes) : lapilli::fs::ReadResult{};
            if (content.status != lapilli::fs::ReadStatus::ok || content.bytes.size() != before.size || stamp_of(file) != before) {
                ++found.errors;
                return;
            }
            add(path, sha256_hex(std::to_string(before.mode) + ":" + std::to_string(before.uid) + ":" + std::to_string(before.gid) + ":" + content.bytes));
        } else {
            ++found.errors;
        }
    }

    void look_into(const std::string& path, const stdfs::path& folder, int depth) {
        if (depth >= kMostDepth) {
            ++found.errors;
            return;
        }
        std::vector<std::string> children;
        for (const auto& entry : stdfs::directory_iterator(folder)) children.push_back(lapilli::fs::to_utf8(entry.path().filename()));
        std::sort(children.begin(), children.end(), lapilli::text::JsLess{});
        add(path, sha256_hex(lapilli::json::stringify(Json(children))));
        for (std::size_t i = 0; i < children.size() && i < kMostChildren; ++i) visit(node_path::join(path, children[i]), depth + 1);
        if (children.size() > kMostChildren) ++found.errors;
    }

    int visited_ = 0;
};

class Targets {
public:
    std::vector<std::string> list;
    void add(const std::string& path) {
        if (std::find(list.begin(), list.end(), path) == list.end()) list.push_back(path);
    }
};

std::string hash_of(const Json& object, const char* key) {
    if (!object.is_object() || !object.contains(key)) throw std::runtime_error(std::string("inventory without ") + key);
    return sha256_hex(lapilli::json::stringify(object[key]));
}

[[maybe_unused]] const char* const kWindowsInventory = R"PS(
$ErrorActionPreference='Stop'
$ProgressPreference='SilentlyContinue'
[Console]::OutputEncoding=[Text.UTF8Encoding]::new()
$u=@(Get-LocalUser | Sort-Object Name | ForEach-Object {
  [ordered]@{name=$_.Name;enabled=$_.Enabled;sid=$_.SID.Value}
})
$t=@(Get-ScheduledTask | Sort-Object TaskPath,TaskName | ForEach-Object {
  [ordered]@{path=$_.TaskPath;name=$_.TaskName;actions=@($_.Actions | ForEach-Object {
    [ordered]@{type=$_.CimClass.CimClassName;id=$_.Id;execute=$_.Execute;arguments=$_.Arguments;workingDirectory=$_.WorkingDirectory;classId=$_.ClassId;data=$_.Data}
  })}
})
$r=@(foreach($p in @('HKLM:\Software\Microsoft\Windows\CurrentVersion\Run','HKCU:\Software\Microsoft\Windows\CurrentVersion\Run')) {
  if(Test-Path $p) {
    $values=Get-ItemProperty $p
    foreach($property in ($values.PSObject.Properties | Where-Object { $_.Name -notin @('PSPath','PSParentPath','PSChildName','PSDrive','PSProvider') } | Sort-Object Name)) {
      [ordered]@{path=$p;name=$property.Name;value=$property.Value}
    }
  }
})
@{users=$u;tasks=$t;autorun=$r} | ConvertTo-Json -Depth 6 -Compress
)PS";

[[maybe_unused]] const char* const kWindowsEvents =
    "$ErrorActionPreference='Stop'; [Console]::OutputEncoding=[Text.UTF8Encoding]::new(); $l=Get-WinEvent -ListLog 'OpenSSH/Operational'; "
    "if (-not $l.IsEnabled) { throw 'disabled' }; try { $e=@(Get-WinEvent -FilterHashtable "
    "@{LogName='OpenSSH/Operational';StartTime=(Get-Date).AddMinutes(-15)} -MaxEvents 5001 | Select-Object "
    "@{Name='at';Expression={$_.TimeCreated.ToUniversalTime().ToString('o')}},Message) } catch { "
    "if($_.FullyQualifiedErrorId -notlike 'NoMatchingEventsFound*') { throw }; $e=@() }; if($e.Count -gt 5000) { throw 'capacity' }; "
    "ConvertTo-Json -InputObject $e -Compress";

[[maybe_unused]] std::string require(const std::optional<std::string>& text) {
    if (!text) throw std::runtime_error("host collector unavailable");
    return *text;
}

} // namespace

FileInventory file_inventory(const Json& catalog, const std::vector<std::string>& watch_paths, const std::string& root, const env::Reader& env) {
    static const std::regex kNodeEntry(R"(^node(?:\.exe)?\s+([\w./\\-]+\.m?js)(?:\s|$))");
    Targets targets;
    for (const std::string& path : watch_paths) targets.add(node_path::resolve(root, path));
    for (const Json& service : fields::list(catalog, "services")) {
        const std::string cwd = fields::text_or_empty(service, "cwd");
        if (cwd.empty()) continue;
        for (const char* name : {"package.json", "package-lock.json", "pnpm-lock.yaml", "yarn.lock", "excubitor.catalog.yaml"}) targets.add(node_path::join(cwd, name));
        const std::string command = fields::text_or_empty(service, "command");
        std::smatch entry;
        if (std::regex_search(command, entry, kNodeEntry, std::regex_constants::match_continuous)) targets.add(node_path::resolve(cwd, entry[1].str()));
    }
    targets.add(node_path::resolve(root, "data/intrusion-config.json"));
    targets.add(node_path::resolve(root, "data/security-defense.json"));
    targets.add(node_path::join(secrets::home_dir(env), ".ssh/authorized_keys"));
#ifdef _WIN32
    for (const char* name : {"APPDATA", "ProgramData"}) {
        const std::string base = env.get(name).value_or("");
        if (!base.empty()) targets.add(node_path::join(base, "Microsoft/Windows/Start Menu/Programs/Startup"));
    }
#elif defined(__linux__)
    for (const char* path : {"/etc/passwd", "/etc/group", "/etc/sudoers", "/etc/sudoers.d", "/etc/ssh/sshd_config", "/etc/ssh/sshd_config.d", "/etc/crontab",
                             "/etc/cron.d", "/etc/systemd/system"}) {
        targets.add(path);
    }
#endif
    Walk walk;
    for (const std::string& path : targets.list) walk.visit(path, 0);
    return std::move(walk.found);
}

std::optional<AuthSignal> parse_ssh_message(const std::string& message, long long at) {
    // A name can be as long as the other side likes; sshd's own lines are short.
    static const std::regex kSignIn(
        R"(\b(Accepted|Failed) (?:publickey|password|keyboard-interactive(?:/pam)?) for (?:invalid user )?(\S+) from ([0-9a-fA-F:.]+) port \d+)");
    const std::string text = message.substr(0, 2048);
    std::smatch part;
    if (!std::regex_search(text, part, kSignIn)) return std::nullopt;
    return AuthSignal{at, part[1] == "Accepted" ? "ssh_success" : "ssh_failure", sha256_hex(part[2].str() + ":" + part[3].str())};
}

std::optional<std::vector<AuthSignal>> read_journal(const std::string& text, long long since) {
    std::vector<AuthSignal> out;
    for (const std::string& line : lapilli::text::split(text, '\n')) {
        if (line.empty()) continue;
        const auto row = lapilli::json::try_parse(line);
        if (!row) return std::nullopt;
        const auto message = fields::text(*row, "MESSAGE");
        const std::string micros = fields::text_or_empty(*row, "__REALTIME_TIMESTAMP");
        if (!message || micros.empty() || micros.size() > 18 || micros.find_first_not_of("0123456789") != std::string::npos) continue;
        const auto signal = parse_ssh_message(*message, require_integer<long long>(micros) / 1000);
        if (signal && signal->at > since) out.push_back(*signal);
    }
    return out;
}

std::vector<Fingerprint> read_windows_inventory(const std::string& text) {
    const Json parsed = lapilli::json::parse(text);
    std::vector<Fingerprint> out;
    for (const char* key : {"users", "tasks", "autorun"}) out.push_back({std::string("windows_") + key, hash_of(parsed, key), std::nullopt});
    return out;
}

std::vector<AuthSignal> read_windows_events(const std::string& text, long long since) {
    std::vector<AuthSignal> out;
    for (const Json& row : lapilli::json::parse(text)) {
        const auto at = parse_iso_datetime(fields::text_or_empty(row, "at"));
        const auto signal = at ? parse_ssh_message(fields::text_or_empty(row, "Message"), *at) : std::nullopt;
        if (signal && signal->at > since) out.push_back(*signal);
    }
    return out;
}

RunCollector real_collector(const env::Reader& env, const std::string& root, const std::atomic<bool>& cancel) {
    return [&env, root, &cancel](const std::string& program, const std::vector<std::string>& args) -> std::optional<std::string> {
        lapilli::process::Spec spec;
        spec.argv = {program};
        spec.argv.insert(spec.argv.end(), args.begin(), args.end());
        spec.cwd = lapilli::fs::from_utf8(root);
        spec.env_mode = lapilli::process::EnvMode::replace;
        for (const char* name : {"PATH", "SystemRoot", "WINDIR", "TEMP", "TMP", "HOME", "USERPROFILE", "PSModulePath"}) {
            if (const auto value = env.get(name); value && !value->empty()) spec.env.emplace_back(name, *value);
        }
        spec.env.emplace_back("LC_ALL", "C.UTF-8");
        spec.timeout = std::chrono::seconds(15);
        spec.max_stdout = 4u << 20;
        const auto result = lapilli::process::run(spec, &cancel);
        const bool ended = !result.spawn_error && !result.timed_out && !result.cancelled && !result.output_overflow && result.exit_code == 0;
        if (!ended || !lapilli::text::js_trim(result.err).empty()) return std::nullopt;
        return lapilli::text::sanitize_utf8(result.out);
    };
}

HostObservation observe_host([[maybe_unused]] long long since, [[maybe_unused]] const RunCollector& run) {
    HostObservation out;
#if defined(_WIN32)
    out.inventory_state = "failed";
    try {
        out.entries = read_windows_inventory(require(run("powershell.exe", {"-NoProfile", "-NonInteractive", "-Command", kWindowsInventory})));
        out.inventory_state = "healthy";
        out.auth = read_windows_events(require(run("powershell.exe", {"-NoProfile", "-NonInteractive", "-Command", kWindowsEvents})), since);
        out.state = "healthy";
    } catch (const std::exception&) {
        out.state = "failed";
    }
#elif defined(__linux__)
    out.inventory_state = "healthy";
    const auto text = run("journalctl", {"--no-pager", "--quiet", "--output=json", "--identifier=sshd", "--since",
                                         "@" + std::to_string(static_cast<long long>(std::floor(static_cast<double>(since) / 1000)))});
    const auto signals = text ? read_journal(*text, since) : std::nullopt;
    out.state = signals ? "healthy" : "failed";
    if (signals) out.auth = *signals;
#endif
    std::stable_sort(out.auth.begin(), out.auth.end(), [](const AuthSignal& a, const AuthSignal& b) { return a.at < b.at; });
    return out;
}

} // namespace excubitor::security_defense
