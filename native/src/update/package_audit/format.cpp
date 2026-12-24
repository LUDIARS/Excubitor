// Domain: update
// The report as text (src/update/package-audit/format.ts).
#include "common/json_fields.hpp"
#include "notify/discord_messages.hpp"
#include "update/package_audit/audit.hpp"

#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::package_audit {
namespace {

using fields::text_or_empty;

constexpr std::size_t kShownIssues = 12;

std::string truncate(const std::string& value, long long max) {
    return static_cast<long long>(lapilli::text::js_length(value)) <= max ? value : lapilli::text::js_slice(value, 0, max - 3) + "...";
}

std::string count(const Json& summary, const char* key) { return std::to_string(static_cast<long long>(fields::number(summary, key).value_or(0))); }

std::string projects_of(const Json& item) {
    std::vector<std::string> names;
    for (const auto& project : fields::list(item, "projects")) names.push_back(notify::escape_discord(project.get<std::string>()));
    return lapilli::text::js_join(names, ", ");
}

std::string update_block(const Json& update) {
    const std::string category = text_or_empty(update, "category");
    const std::string latest = text_or_empty(update, "latest");
    const std::string wanted = text_or_empty(update, "wanted");
    const std::string notes = text_or_empty(update, "releaseNotes");
    const std::string url = text_or_empty(update, "releaseUrl");
    std::string out = "• **" + notify::escape_discord(text_or_empty(update, "packageName")) + "** " + fields::text(update, "current").value_or("未導入") + " → " + latest;
    if (!wanted.empty() && wanted != latest) out += "（レンジ内 " + wanted + "）";
    out += std::string(" [") + (category == "safe" ? "安全" : category == "major" ? "メジャー/破壊的" : "ネイティブ/再ビルド要") + "]";
    out += "\n  使用: " + projects_of(update);
    out += "\n  更新内容: " + (notes.empty() ? "リリースノート未取得" : truncate(notes, 420));
    if (!url.empty()) out += "\n  " + url;
    return out;
}

std::string vulnerability_block(const Json& vulnerability) {
    std::string fix = text_or_empty(vulnerability, "fixVersion");
    fix = fix.empty() ? "自動修正なし" : fix + (fields::is_true(vulnerability, "isBreakingFix") ? " (major)" : "");
    std::string out = "• **" + notify::escape_discord(text_or_empty(vulnerability, "packageName")) + "** [" + text_or_empty(vulnerability, "severity") + "] range " +
                      text_or_empty(vulnerability, "range") + "\n  使用: " + projects_of(vulnerability) + " / fix: " + fix;
    const Json& titles = fields::list(vulnerability, "advisoryTitles");
    const Json& urls = fields::list(vulnerability, "advisoryUrls");
    if (!titles.empty()) out += "\n  " + truncate(titles[0].get<std::string>(), 240);
    if (!urls.empty()) out += "\n  " + urls[0].get<std::string>();
    return out;
}

std::vector<std::string> blocks_of(const Json& report) {
    const Json& summary = report["summary"];
    std::vector<std::string> blocks{"📦 **Excubitor パッケージ日次監査 — " + text_or_empty(report, "capturedAt").substr(0, 10) + "**\n更新 " + count(summary, "total") + "件（安全 " +
                                    count(summary, "safe") + " / メジャー " + count(summary, "major") + " / ネイティブ " + count(summary, "native") + "）\n脆弱性 " +
                                    count(summary, "vulnerabilities") + "件 / 対象リポ " + count(summary, "localTargets") + " / グローバル " + count(summary, "globalPackages") + " packages"};
    const Json& updates = fields::list(report, "updates");
    blocks.emplace_back(updates.empty() ? "✅ パッケージ更新はありません。" : "**更新一覧**");
    for (const auto& update : updates) blocks.push_back(update_block(update));
    const Json& vulnerabilities = fields::list(report, "vulnerabilities");
    blocks.emplace_back(vulnerabilities.empty() ? "✅ npm audit の脆弱性アラートはありません。" : "**脆弱性アラート**");
    for (const auto& vulnerability : vulnerabilities) blocks.push_back(vulnerability_block(vulnerability));

    std::vector<std::string> gaps;
    std::vector<std::string> important;
    for (const auto& issue : fields::list(report, "issues")) {
        const std::string code = text_or_empty(issue, "code");
        const std::string target = "• " + notify::escape_discord(text_or_empty(issue, "target"));
        const std::string message = truncate(text_or_empty(issue, "message"), 180);
        if (code == "npm_audit_lock_missing") {
            gaps.push_back(target + " — " + message);
        } else {
            important.push_back(target + ": " + code + " — " + message);
        }
    }
    if (!gaps.empty()) blocks.push_back("**npm audit 未実施 (" + std::to_string(gaps.size()) + ")**\n" + lapilli::text::js_join(gaps, "\n"));
    if (!important.empty()) {
        const std::size_t all = important.size();
        important.resize(std::min(all, kShownIssues));
        if (important.size() < all) important.push_back("• ほか " + std::to_string(all - kShownIssues) + "件");
        blocks.push_back("**監査上の注意 (" + std::to_string(all) + ")**\n" + lapilli::text::js_join(important, "\n"));
    }
    return blocks;
}

} // namespace

std::string format_text(const Json& report) { return lapilli::text::js_join(blocks_of(report), "\n\n"); }

std::vector<std::string> format_discord(const Json& report) { return notify::pack_discord_messages(blocks_of(report)); }

} // namespace excubitor::package_audit
