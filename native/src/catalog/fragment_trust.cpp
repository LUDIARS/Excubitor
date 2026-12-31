// Domain: catalog
#include "catalog/fragment_trust.hpp"

#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <filesystem>
#include <regex>
#include <system_error>

namespace excubitor::catalog {

namespace {

constexpr std::size_t kMaxGitFileBytes = 1u << 20;

std::string normalize_absolute(const std::string& cwd, const std::string& path) {
    return node_path::forward_slashes(node_path::resolve(cwd, path));
}

std::optional<std::string> read_text(const std::string& path, bool* missing = nullptr) {
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxGitFileBytes);
    if (missing != nullptr) *missing = read.status == lapilli::fs::ReadStatus::missing;
    if (read.status != lapilli::fs::ReadStatus::ok) return std::nullopt;
    return lapilli::text::sanitize_utf8(read.bytes);
}

std::optional<std::string> git_directory(const std::string& repository_path) {
    const std::string marker = node_path::join(repository_path, ".git");
    std::error_code ec;
    if (std::filesystem::is_directory(lapilli::fs::from_utf8(marker), ec)) return marker;
    const auto text = read_text(marker);
    if (!text) return std::nullopt;
    static const std::regex kGitDir(R"((?:^|[\r\n])gitdir:[ \t\r\n]*([^\r\n]+))", std::regex::icase);
    std::smatch match;
    if (!std::regex_search(*text, match, kGitDir)) return std::nullopt;
    return node_path::resolve(repository_path, lapilli::text::js_trim(match[1].str()));
}

std::vector<std::string> explicit_trusted_repositories(const env::Reader& env) {
    std::vector<std::string> out;
    for (const std::string& item : lapilli::text::split(lapilli::text::js_trim(env.get("EXCUBITOR_TRUSTED_FRAGMENT_REPOS").value_or("")), ',')) {
        const std::string trimmed = lapilli::text::js_trim(item);
        if (!trimmed.empty()) out.push_back(trimmed);
    }
    return out;
}

std::optional<std::string> github_owner(const std::string& remote_url) {
    static const std::regex kOwner(R"(github\.com[/:]([^/]+)/)", std::regex::icase);
    std::smatch match;
    if (!std::regex_search(remote_url, match, kOwner)) return std::nullopt;
    return env::locale_lower_en_us(match[1].str());
}

} // namespace

std::optional<std::string> origin_remote_url(const std::string& repository_path) {
    const auto git_dir = git_directory(repository_path);
    if (!git_dir) return std::nullopt;
    std::string common_dir = *git_dir;
    bool missing = false;
    if (const auto configured = read_text(node_path::join(*git_dir, "commondir"), &missing)) {
        const std::string trimmed = lapilli::text::js_trim(*configured);
        if (!trimmed.empty()) common_dir = node_path::resolve(*git_dir, trimmed);
    } else if (!missing) {
        return std::nullopt;
    }
    const auto config = read_text(node_path::join(common_dir, "config"));
    if (!config) return std::nullopt;
    static const std::regex kSection(R"(^\s*\[([^\]]+)\]\s*$)");
    static const std::regex kOrigin(R"(^remote\s+"origin"$)", std::regex::icase);
    static const std::regex kUrl(R"(^\s*url\s*=\s*(.+?)\s*$)");
    bool in_origin = false;
    for (std::string line : lapilli::text::split(*config, '\n')) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::smatch match;
        if (std::regex_match(line, match, kSection)) {
            const std::string name = match[1].str();
            in_origin = std::regex_match(name, kOrigin);
            continue;
        }
        if (!in_origin) continue;
        if (std::regex_match(line, match, kUrl) && match[1].length() > 0) return match[1].str();
    }
    return std::nullopt;
}

bool is_trusted_fragment_repository(const env::Reader& env, const std::string& cwd, const std::string& repository_path,
                                    const std::string& repository_name) {
    const std::string path_key = env::locale_lower_en_us(normalize_absolute(cwd, repository_path));
    const std::string name_key = env::locale_lower_en_us(repository_name);
    for (const std::string& entry : explicit_trusted_repositories(env)) {
        if (env::locale_lower_en_us(entry) == name_key
            || env::locale_lower_en_us(normalize_absolute(cwd, entry)) == path_key) {
            return true;
        }
    }
    const auto remote = origin_remote_url(repository_path);
    return remote && github_owner(*remote) == std::optional<std::string>("ludiars");
}

} // namespace excubitor::catalog
