// Domain: update
#include "update/ergo_watch/messages.hpp"

#include "common/js_object.hpp"
#include "common/json_fields.hpp"
#include "common/text_scan.hpp"
#include "notify/discord_messages.hpp"
#include "update/ergo_watch/redact.hpp"

#include <lapilli/ordered.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <map>
#include <optional>

namespace excubitor::ergo_watch {
namespace {

using fields::text_or_empty;
using lapilli::text::js_trim;

constexpr std::size_t kMaxPendingLines = 10;
constexpr const char* kNoNewEvents = "新規なし";

bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
bool is_hex_unit(char16_t unit) { return unit < 0x80 && is_hex(static_cast<char>(unit)); }

std::string label(const std::map<std::string, std::string>& labels, const std::string& key, const std::string& otherwise) {
    const auto found = labels.find(key);
    return found == labels.end() ? otherwise : found->second;
}

std::string plain(const std::string& value) { return notify::escape_discord(redact_value(js_trim(value))); }

/** A full SHA in a text is shown short: redact_value would make [hex] of it. */
std::string shorten_shas(const std::string& value) {
    const std::u16string text = lapilli::text::to_utf16(value);
    return lapilli::text::to_utf8(text_scan::replace_all(text, [](std::u16string_view whole, std::size_t at) -> std::optional<text_scan::Match> {
        if (!text_scan::at_boundary(whole, at)) return std::nullopt;
        const std::size_t end = text_scan::skip_while(whole, at, is_hex_unit);
        if (end - at != 40 || !text_scan::at_boundary(whole, end)) return std::nullopt;
        return text_scan::Match{end, lapilli::text::to_utf16(sha7(lapilli::text::to_utf8(whole.substr(at, 40))))};
    }));
}

std::string owner_label(const std::string& owner) {
    static const std::map<std::string, std::string> kLabels{{"host", "ホストの宣言"}, {"ergo", "Ergo のマニフェスト"}, {"upm", "Unity の Packages/manifest.json"}};
    return label(kLabels, owner, owner.empty() ? "不明" : plain(owner));
}

std::string origin_label(const Json& event) {
    static const std::map<std::string, std::string> kLabels{{"pf", "Pf の委託"}, {"ai", "AI の委託"}, {"human", "人"}, {"unknown", "不明"}};
    const std::string origin = fields::text(event, "origin").value_or("unknown");
    const std::string trigger = text_or_empty(event, "trigger");
    const std::string base = label(kLabels, origin, "不明");
    return origin == "ai" && !js_trim(trigger).empty() ? base + " (" + plain(trigger) + ")" : base;
}

std::string dependency_label(const std::string& name, const std::string& code) {
    const std::string trimmed = js_trim(code);
    return !trimmed.empty() && trimmed != js_trim(name) ? plain(name) + " (" + plain(code) + ")" : plain(name);
}

std::string pin_label(const Json& event) {
    std::vector<std::string> parts;
    for (auto part : {js_trim(text_or_empty(event, "from_tag")), sha7(text_or_empty(event, "from_rev"))}) {
        if (!part.empty()) parts.push_back(std::move(part));
    }
    return parts.empty() ? "—" : code_span(lapilli::text::js_join(parts, " / "));
}

/** `before` the number and `after` it; "" without one. */
std::string counted(const Json& event, const char* key, const std::string& before, const std::string& after) {
    const auto count = fields::number(event, key);
    return count ? before + std::to_string(static_cast<long long>(*count)) + after : std::string();
}

std::string review_number(const Json& event) {
    const std::string number = counted(event, "review", "#", "");
    return number.empty() ? "—" : number;
}

std::string headline(const Json& event) {
    const std::string kind = text_or_empty(event, "kind");
    const std::string head = code_span(sha7(text_or_empty(event, "to_rev")));
    const std::string subject = plain(text_or_empty(event, "host")) + " の依存 " + dependency_label(text_or_empty(event, "dependency"), text_or_empty(event, "code"));
    const std::string prefix = fields::is_true(event, "private") ? "🔒 " : "";
    const std::string behind = counted(event, "behind", "、", " コミット先");
    if (kind == "tag") {
        return prefix + "**" + subject + " に新しいタグ " + code_span(text_or_empty(event, "to_tag")) + "** (今の pin は " + pin_label(event) + behind + ")";
    }
    if (kind == "track") {
        return prefix + "**" + subject + " の追跡ブランチが進みました** (先頭 " + head + "、今の pin は " + pin_label(event) + behind +
               counted(event, "since_notified", "、前回の通知から +", "") + ")";
    }
    if (kind == "off-main") {
        return prefix + "⚠️ **" + subject + " の pin が追跡ブランチ上にありません** (pin " + pin_label(event) + "、追跡ブランチの先頭 " + head + ")";
    }
    const std::string origin = "由来: " + origin_label(event);
    if (kind == "run") return prefix + "**" + subject + " を対象にした委託が進行中** (" + origin + ")";
    const std::string review = "Revisor local PR " + review_number(event) + "、" + origin;
    if (kind == "review") return prefix + "**" + subject + " に審査中の更新** (" + review + "、head " + code_span(text_or_empty(event, "head")) + ")";
    return prefix + "**" + subject + " の更新がマージされました** (" + review + (text_or_empty(event, "to_rev").empty() ? "" : "、main " + head) + ")";
}

std::string details(const Json& event) {
    const std::string kind = text_or_empty(event, "kind");
    const std::string owner = "持ち主: " + owner_label(text_or_empty(event, "owner"));
    if (kind == "review") return owner + "。マージ後に main の更新として知らせます。";
    if (kind == "run") return owner + "。審査に出たら審査中の更新として知らせます。";
    const std::string next = text_or_empty(event, "next");
    std::string out = owner + (js_trim(next).empty() ? "" : " → 次の操作: " + code_span(next));
    if (kind == "tag" || kind == "track") {
        out += fields::is_true(event, "strict_ok") ? "\nSTRICT で通ります。" : "\nSTRICT では通りません (タグの無い pin になります)。";
    }
    if (text_or_empty(event, "as_of") == "sibling-last-fetch") out += "\n値は兄弟チェックアウトの最後の fetch 時点です。";
    return out;
}

std::string kind_label(const std::string& kind) {
    static const std::map<std::string, std::string> kLabels{{"tag", "新しいタグ"}, {"track", "main の更新"}, {"off-main", "pin が追跡ブランチ外"},
                                                            {"run", "作業中の委託"}, {"review", "審査中"}, {"merged", "マージ済み"}};
    return label(kLabels, kind, kind);
}

std::string pending_line(const Json& entry) {
    const std::string kind = text_or_empty(entry, "kind");
    const std::string line = "• " + dependency_label(text_or_empty(entry, "dependency"), "") + ": " + kind_label(kind);
    if (kind == "tag") return line + " " + code_span(text_or_empty(entry, "to_tag"));
    if (kind == "track" || kind == "off-main") return line + " " + code_span(sha7(text_or_empty(entry, "to_rev"))) + counted(entry, "behind", " (", " 先)");
    if (kind == "review" || kind == "merged") return line + counted(entry, "review", " #", "");
    return line;
}

std::string host_block(const Json& report) {
    const Json& pending = fields::list(report, "pending");
    const std::string host = "**" + plain(text_or_empty(report, "host")) + "** — ";
    if (pending.empty()) return host + "未解消なし";
    lapilli::OrderedMap<std::string, int> counts;
    for (const auto& entry : pending) {
        const std::string kind = text_or_empty(entry, "kind");
        counts.set(kind, counts.get_copy(kind).value_or(0) + 1);
    }
    std::vector<std::string> breakdown;
    for (const auto& [kind, count] : counts) breakdown.push_back(kind_label(kind) + " " + std::to_string(count));
    std::string out = host + "未解消 " + std::to_string(pending.size()) + " 件 (" + lapilli::text::js_join(breakdown, " / ") + ")";
    const std::size_t shown = std::min(pending.size(), kMaxPendingLines);
    for (std::size_t i = 0; i < shown; ++i) out += "\n" + pending_line(pending[i]);
    if (shown < pending.size()) out += "\n• ほか " + std::to_string(pending.size() - shown) + " 件";
    return out;
}

std::string source_label(const Json& sources, const char* name) {
    static const std::map<std::string, std::string> kLabels{{"ok", "取得"}, {"unavailable", "届かない"}, {"off", "未設定"}};
    return label(kLabels, text_or_empty(sources, name), "未設定");
}

} // namespace

std::string sha7(const std::string& rev) {
    const bool is_rev = rev.size() >= 7 && rev.size() <= 40 && std::all_of(rev.begin(), rev.end(), is_hex);
    return is_rev ? lapilli::text::ascii_lower(rev.substr(0, 7)) : std::string();
}

std::string code_span(const std::string& value) {
    std::string safe = redact_value(shorten_shas(js_trim(value)));
    std::replace(safe.begin(), safe.end(), '`', '\'');
    return safe.empty() ? "—" : "`" + safe + "`";
}

std::vector<std::string> format_event_message(const Json& event) { return notify::split_discord_block(headline(event) + "\n" + details(event)); }

std::vector<std::string> format_daily_summary(const std::string& date, long long new_events, std::vector<Json> reports, const Json& sources) {
    std::string head = "📦 **Ergo パッケージ更新 日次要約 — " + date + "**\n";
    head += new_events > 0 ? "前回の要約以降の新しい出来事 " + std::to_string(new_events) + " 件" : kNoNewEvents;
    if (sources.is_object()) head += "\n取得元: Revisor " + source_label(sources, "revisor") + " / Concordia " + source_label(sources, "concordia");
    std::vector<std::string> blocks{std::move(head)};
    if (reports.empty()) blocks.emplace_back("監視中のホストの報告がありません。");
    std::stable_sort(reports.begin(), reports.end(), [](const Json& a, const Json& b) { return js::locale_compare(text_or_empty(a, "host"), text_or_empty(b, "host")) < 0; });
    for (const auto& report : reports) blocks.push_back(host_block(report));
    return notify::pack_discord_messages(blocks);
}

std::string format_run_text(std::size_t event_count, const std::vector<std::string>& messages) {
    std::vector<std::string> parts;
    if (event_count == 0) parts.emplace_back(kNoNewEvents);
    parts.insert(parts.end(), messages.begin(), messages.end());
    return lapilli::text::js_join(parts, "\n\n");
}

} // namespace excubitor::ergo_watch
