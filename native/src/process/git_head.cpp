// Domain: service-startup
#include "process/git_head.hpp"

#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <filesystem>
#include <regex>
#include <system_error>

namespace excubitor::process {

namespace {

namespace stdfs = std::filesystem;

constexpr std::size_t kShortHashLength = 12;
constexpr int kMaxParentWalk = 64;
constexpr std::size_t kMaxGitFileBytes = 64u << 20;

std::optional<std::string> read_text(const std::string& path) {
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxGitFileBytes);
    if (read.status != lapilli::fs::ReadStatus::ok) return std::nullopt;
    return lapilli::text::sanitize_utf8(read.bytes);
}

bool is_full_hash(const std::string& value) {
    static const std::regex kHash("^[0-9a-f]{40}([0-9a-f]{24})?$");
    return std::regex_match(value, kHash);
}

std::string resolve_pointer(const std::string& base, const std::string& pointer) {
    return node_path::is_absolute(pointer) ? pointer : node_path::resolve(base, pointer);
}

std::string resolve_common_dir(const std::string& git_dir) {
    const auto text = read_text(node_path::join(git_dir, "commondir"));
    if (!text) return git_dir;
    const std::string pointer = lapilli::text::js_trim(*text);
    return pointer.empty() ? git_dir : resolve_pointer(git_dir, pointer);
}

/** parseGitDirPointer: /^gitdir:\s*(.+)$/m */
std::optional<std::string> parse_git_dir_pointer(const std::string& text) {
    for (std::string line : lapilli::text::split(text, '\n')) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("gitdir:", 0) != 0) continue;
        const std::string pointer = lapilli::text::js_trim(line.substr(7));
        if (!pointer.empty()) return pointer;
    }
    return std::nullopt;
}

std::optional<std::string> find_packed_ref(const std::string& packed, const std::string& ref) {
    for (std::string line : lapilli::text::split(packed, '\n')) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#' || line[0] == '^') continue;
        const std::size_t space = line.find(' ');
        if (space == std::string::npos || space == 0) continue;
        if (lapilli::text::js_trim(line.substr(space + 1)) == ref) {
            const std::string hash = line.substr(0, space);
            return is_full_hash(hash) ? std::optional<std::string>(hash) : std::nullopt;
        }
    }
    return std::nullopt;
}

std::optional<std::string> resolve_ref(const GitCheckout& checkout, const std::string& ref) {
    std::vector<std::string> dirs{checkout.git_dir};
    if (checkout.common_dir != checkout.git_dir) dirs.push_back(checkout.common_dir);
    for (const std::string& dir : dirs) {
        if (const auto loose = read_text(node_path::join(dir, ref))) {
            const std::string trimmed = lapilli::text::js_trim(*loose);
            if (is_full_hash(trimmed)) return trimmed;
        }
    }
    const auto packed = read_text(node_path::join(checkout.common_dir, "packed-refs"));
    return packed ? find_packed_ref(*packed, ref) : std::nullopt;
}

struct HeadRead {
    bool readable = false;
    std::optional<std::string> branch;
    std::optional<std::string> hash;
};

HeadRead read_git_head(const GitCheckout& checkout) {
    const auto head = read_text(node_path::join(checkout.git_dir, "HEAD"));
    if (!head) return {};
    const std::string trimmed = lapilli::text::js_trim(*head);
    static const std::regex kSymbolic(R"(^ref:\s*(\S+)$)");
    std::smatch match;
    if (!std::regex_match(trimmed, match, kSymbolic)) {
        if (!is_full_hash(trimmed)) return {};
        return {true, "HEAD", trimmed.substr(0, kShortHashLength)};
    }
    const std::string ref = match[1].str();
    const auto full = resolve_ref(checkout, ref);
    return {true, ref.rfind("refs/heads/", 0) == 0 ? ref.substr(11) : ref, full ? std::optional<std::string>(full->substr(0, kShortHashLength)) : std::nullopt};
}

/** `git rev-parse <option> HEAD`, trimmed. */
std::optional<std::string> git_rev_parse(const std::string& option, const std::string& cwd) {
    lapilli::process::Spec spec;
    spec.argv = {"git", "rev-parse", option, "HEAD"};
    spec.cwd = lapilli::fs::from_utf8(cwd);
    spec.timeout = std::chrono::milliseconds(5000);
    spec.max_stderr = 64u << 10;
    spec.stderr_tail_only = true;
    const lapilli::process::Result result = lapilli::process::run(spec);
    if (!result.ok()) return std::nullopt;
    const std::string trimmed = lapilli::text::js_trim(result.out);
    return trimmed.empty() ? std::nullopt : std::optional<std::string>(trimmed);
}

} // namespace

std::optional<GitCheckout> locate_git_checkout(const std::string& cwd) {
    std::string current = node_path::resolve(cwd);
    for (int depth = 0; depth < kMaxParentWalk; ++depth) {
        const std::string dot_git = node_path::join(current, ".git");
        std::error_code ec;
        const stdfs::file_status status = stdfs::status(lapilli::fs::from_utf8(dot_git), ec);
        if (!ec && status.type() == stdfs::file_type::directory) {
            return GitCheckout{current, dot_git, resolve_common_dir(dot_git)};
        }
        if (!ec && status.type() == stdfs::file_type::regular) {
            const auto text = read_text(dot_git);
            const auto pointer = text ? parse_git_dir_pointer(*text) : std::nullopt;
            if (!pointer) return std::nullopt;
            const std::string git_dir = resolve_pointer(current, *pointer);
            return GitCheckout{current, git_dir, resolve_common_dir(git_dir)};
        }
        const std::string parent = node_path::dirname(current);
        if (parent == current) return std::nullopt;
        current = parent;
    }
    return std::nullopt;
}

GitHead read_head(const std::optional<GitCheckout>& checkout, const std::string& cwd) {
    if (checkout) {
        const HeadRead head = read_git_head(*checkout);
        if (head.readable) return {head.branch, head.hash};
    }
    return {git_rev_parse("--abbrev-ref", cwd), git_rev_parse("--short=12", cwd)};
}

std::optional<std::string> read_head_hash(const std::string& cwd) {
    if (const auto checkout = locate_git_checkout(cwd)) {
        const HeadRead head = read_git_head(*checkout);
        if (head.readable) return head.hash;
    }
    return git_rev_parse("--short=12", cwd);
}

} // namespace excubitor::process
