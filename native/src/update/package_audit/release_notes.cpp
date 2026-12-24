// Domain: update
#include "update/package_audit/release_notes.hpp"

#include "common/json_fields.hpp"
#include "common/text_scan.hpp"
#include "monitor/periodic.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <chrono>
#include <map>
#include <utility>

namespace excubitor::package_audit {
namespace {

using fields::text_or_empty;

constexpr long long kSummaryLimit = 420;
constexpr std::size_t kAtOnce = 4;

struct ReleaseNote {
    std::optional<std::string> text;
    std::optional<std::string> url;
};

bool is_repository_name(const std::string& name) {
    return !name.empty() && std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
    });
}

bool tag_is_version(const std::string& tag, const std::string& version) {
    return tag == version || tag == "v" + version || tag.ends_with("@" + version) || tag.ends_with("-" + version);
}

std::optional<std::string> github_page(const std::string& value) {
    const auto url = lapilli::url::parse(value);
    return url && url->protocol == "https:" && url->hostname == "github.com" ? std::optional(url->href()) : std::nullopt;
}

ReleaseNote find_release(const Json& metadata, const std::string& version, const ReleaseNoteOptions& options) {
    const Json* const named = fields::member(metadata, "repository");
    const auto repository = named == nullptr ? std::nullopt : github_repository(*named);
    if (!repository) return {};
    const std::string all_releases = "https://github.com/" + *repository + "/releases";
    try {
        lapilli::http::ClientRequest request;
        request.url = "https://api.github.com/repos/" + *repository + "/releases?per_page=30";
        request.headers = {{"accept", "application/vnd.github+json"}, {"x-github-api-version", "2022-11-28"}};
        if (!options.github_token.empty()) request.headers.emplace_back("authorization", "Bearer " + options.github_token);
        request.user_agent = "Excubitor-package-audit";
        request.redirect = lapilli::http::RedirectMode::error;
        request.timeout = std::chrono::seconds(8);
        const auto response = options.fetch(request);
        if (!response.ok()) return {std::nullopt, all_releases};
        const Json releases = response.json();
        for (const auto& release : releases) {
            if (!tag_is_version(text_or_empty(release, "tag_name"), version)) continue;
            return {summarize_release(release), github_page(text_or_empty(release, "html_url")).value_or(all_releases)};
        }
    } catch (const std::exception&) {
        // Unreachable, or not the expected JSON: the report links the list of releases.
    }
    return {std::nullopt, all_releases};
}

Json issue_of(const Json& scope, const std::string& target, const char* code, const std::string& message) {
    Json issue = Json::object();
    issue["scope"] = scope;
    issue["target"] = target;
    issue["code"] = code;
    issue["message"] = message;
    return issue;
}

} // namespace

std::optional<std::string> github_repository(const Json& repository) {
    std::string address = repository.is_string() ? repository.get<std::string>() : text_or_empty(repository, "url");
    if (address.starts_with("git+")) address.erase(0, 4);
    for (const std::string prefix : {"git@github.com:", "github:"}) {
        if (address.starts_with(prefix)) address = "https://github.com/" + address.substr(prefix.size());
    }
    auto url = lapilli::url::parse(address);
    // ssh:// and git:// are read as https:// is, to have their host.
    if (url && url->opaque.starts_with("//")) url = lapilli::url::parse("https:" + url->opaque);
    if (!url || url->hostname != "github.com") return std::nullopt;
    std::string path = url->pathname;
    if (path.ends_with(".git")) path.resize(path.size() - 4);
    std::vector<std::string> parts;
    for (auto& part : lapilli::text::split(path, '/')) {
        if (!part.empty()) parts.push_back(std::move(part));
    }
    if (parts.size() < 2 || !is_repository_name(parts[0]) || !is_repository_name(parts[1])) return std::nullopt;
    return parts[0] + "/" + parts[1];
}

std::optional<std::string> summarize_release(const Json& release) {
    std::string body = text_or_empty(release, "body");
    for (std::size_t open = body.find("<!--"); open != std::string::npos; open = body.find("<!--", open + 1)) {
        const std::size_t close = body.find("-->", open + 4);
        if (close == std::string::npos) break;
        body.replace(open, close + 3 - open, " ");
    }
    std::u16string line;
    for (const char16_t unit : lapilli::text::to_utf16(body)) {
        const bool blank = text_scan::is_space(unit) || std::u16string_view(u"#*_`>|[]").find(unit) != std::u16string_view::npos;
        if (!blank) {
            line += unit;
        } else if (!line.empty() && line.back() != u' ') {
            line += u' ';
        }
    }
    std::string summary = lapilli::text::js_trim(lapilli::text::to_utf8(line));
    if (summary.empty()) summary = lapilli::text::js_trim(text_or_empty(release, "name"));
    if (summary.empty()) return std::nullopt;
    if (static_cast<long long>(lapilli::text::js_length(summary)) <= kSummaryLimit) return summary;
    return lapilli::text::js_slice(summary, 0, kSummaryLimit - 3) + "...";
}

Json add_release_notes(Json& updates, const Npm& npm, const ReleaseNoteOptions& options) {
    using Version = std::pair<std::string, std::string>;
    const auto version_of = [](const Json& update) { return Version{text_or_empty(update, "packageName"), text_or_empty(update, "latest")}; };
    std::vector<std::pair<Version, Json>> wanted;
    for (const auto& update : updates) {
        const auto version = version_of(update);
        const auto known = std::find_if(wanted.begin(), wanted.end(), [&version](const auto& item) { return item.first == version; });
        if (known == wanted.end()) {
            wanted.emplace_back(version, update["scope"]);
        } else {
            known->second = update["scope"];
        }
    }
    const std::size_t looked_up = std::min(wanted.size(), options.max_packages);
    std::vector<ReleaseNote> notes(looked_up);
    std::vector<Json> failed(looked_up);
    monitor::for_each_limited(looked_up, kAtOnce, [&](std::size_t i) {
        const auto& [version, scope] = wanted[i];
        const auto metadata = npm.metadata(options.cwd, version.first, version.second);
        if (metadata.value) {
            notes[i] = find_release(*metadata.value, version.second, options);
        } else {
            failed[i] = issue_of(scope, version.first, "release_notes_metadata_failed", metadata.message);
        }
    });
    Json issues = Json::array();
    for (auto& issue : failed) {
        if (!issue.is_null()) issues.push_back(std::move(issue));
    }
    if (looked_up < wanted.size()) {
        issues.push_back(issue_of("local", "release-notes", "release_notes_limit",
                                  "release notes limited to " + std::to_string(looked_up) + " of " + std::to_string(wanted.size()) + " package versions"));
    }
    for (auto& update : updates) {
        const auto version = version_of(update);
        for (std::size_t i = 0; i < looked_up; ++i) {
            if (wanted[i].first != version) continue;
            update["releaseNotes"] = fields::or_null(notes[i].text);
            update["releaseUrl"] = fields::or_null(notes[i].url);
        }
    }
    return issues;
}

} // namespace excubitor::package_audit
