// Domain: service-startup
#include "process/git_lock_recovery.hpp"

#include "common/json_fields.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <array>
#include <regex>

namespace excubitor::process {
namespace {

using lapilli::Json;

std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t from = 0;
    for (;;) {
        const auto end = text.find('\n', from);
        std::string line = text.substr(from, end == std::string::npos ? std::string::npos : end - from);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (end == std::string::npos) return lines;
        from = end + 1;
    }
}

bool drive_absolute(const std::string& path) {
    return path.size() >= 3 && ((path[0] >= 'a' && path[0] <= 'z') || (path[0] >= 'A' && path[0] <= 'Z')) && path[1] == ':' &&
           (path[2] == '/' || path[2] == '\\');
}

/** path.win32.resolve(cwd, path) for drive paths. */
std::string win32_resolve(const std::string& cwd, const std::string& path) {
    const std::string full = drive_absolute(path) ? path : cwd + "\\" + path;
    std::vector<std::string> parts;
    std::string part;
    const auto flush = [&] {
        if (part == "..") {
            if (parts.size() > 1) parts.pop_back();
        } else if (!part.empty() && part != ".") parts.push_back(part);
        part.clear();
    };
    for (const char c : full) {
        if (c == '/' || c == '\\') flush();
        else part += c;
    }
    flush();
    std::string out;
    for (const auto& item : parts) out += (out.empty() ? "" : "\\") + item;
    return parts.size() == 1 ? out + "\\" : out;
}

/** path.win32.relative(base, path) when `path` is below `base`, else "". */
std::string below(const std::string& base, const std::string& path) {
    const std::string prefix = lapilli::text::ascii_lower(base) + "\\";
    if (path.size() <= prefix.size() || lapilli::text::ascii_lower(path.substr(0, prefix.size())) != prefix) return {};
    return path.substr(prefix.size());
}

/** The lock files git named, one diagnostic a line. */
std::vector<std::string> reported_locks(const std::string& cwd, const std::string& text) {
    static const std::regex pattern(
        R"(^(?:fatal|error): (?:update_ref failed for ref '[^'\r\n]+': )?(?:cannot lock ref '[^'\r\n]+': )?[Uu]nable to create '([^'\r\n]+\.lock)': File exists\.?$)");
    std::vector<std::string> out;
    for (const auto& line : lines_of(text)) {
        std::smatch match;
        if (line.size() < 4096 && std::regex_match(line, match, pattern)) out.push_back(win32_resolve(cwd, match[1].str()));
    }
    return out;
}

bool checkout_has_lock(const std::string& command, const std::string& cwd, const std::string& text, const GitLockDeps& deps) {
    const auto reported = reported_locks(cwd, text);
    if (reported.empty()) return false;
    const auto dirs = deps.run(command, {"rev-parse", "--path-format=absolute", "--git-dir", "--git-common-dir"}, cwd, std::chrono::seconds(5));
    std::string out = dirs.stdout_text;
    while (!out.empty() && lapilli::text::js_trim(out.substr(out.size() - 1)).empty()) out.pop_back();
    const auto lines = lines_of(out);
    if (!dirs.ok || lines.size() != 2 || !drive_absolute(lines[0]) || !drive_absolute(lines[1])) return false;
    const std::string git_dir = win32_resolve(cwd, lines[0]);
    const std::string common_dir = win32_resolve(cwd, lines[1]);
    for (const auto& path : reported) {
        const std::string local = below(git_dir, path);
        const std::string shared = below(common_dir, path);
        const bool ref = shared.rfind("refs\\", 0) == 0 && shared.size() > 10 && shared.compare(shared.size() - 5, 5, ".lock") == 0;
        if (local != "index.lock" && local != "HEAD.lock" && shared != "packed-refs.lock" && !ref) continue;
        // The lock may have gone since git ended: only a file that is there now is worth asking about.
        if (deps.is_file(path)) return true;
    }
    return false;
}

std::string refusal_reason(const std::string& stdout_text) {
    const auto response = lapilli::json::try_parse(stdout_text);
    const Json* error = response ? fields::member(*response, "error") : nullptr;
    const auto code = error != nullptr ? fields::text(*error, "code") : std::nullopt;
    const auto message = error != nullptr ? fields::text(*error, "message") : std::nullopt;
    static const std::regex code_pattern("^[a-z][a-z0-9_]{0,63}$");
    if (!code || !message || !std::regex_match(*code, code_pattern)) return "missing refusal details in CLI response";
    // Structor can wrap git's own words in these two.
    if (*code == "git_failed" || *code == "not_a_repository") return "[" + *code + "] could not inspect the checkout";
    std::u16string units = lapilli::text::to_utf16(*message);
    for (auto& unit : units) {
        if (unit <= 0x1F || (unit >= 0x7F && unit <= 0x9F)) unit = u' ';
    }
    if (units.size() > 400) units.resize(400);
    return "[" + *code + "] " + lapilli::text::to_utf8(units);
}

} // namespace

std::optional<std::string> structor_executable(const std::optional<std::string>& local_app_data) {
    if (!local_app_data || !drive_absolute(*local_app_data)) return std::nullopt;
    return win32_resolve(*local_app_data, "Structor\\bin\\structor.exe");
}

ExecResult recover_git_lock(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                            const ExecResult& failure, const GitLockDeps& deps) {
    static constexpr std::array<const char*, 10> kWrites = {"add", "branch", "checkout", "commit", "fetch",
                                                            "merge", "reset", "stash", "switch", "update-ref"};
    if (failure.ok || !failure.code || !is_git_command(command) || args.empty() ||
        std::find(kWrites.begin(), kWrites.end(), args[0]) == kWrites.end()) return failure;
    if (!checkout_has_lock(command, cwd, failure.stderr_text, deps)) return failure;
    ExecResult result = failure;
    if (!deps.structor) {
        result.code = std::nullopt;
        result.stderr_text += "\nStructor unavailable: expected %LOCALAPPDATA%/Structor/bin/structor.exe";
        return result;
    }
    const auto recovered = deps.run(*deps.structor, {"lock", "clear", cwd, "--json"}, cwd, std::chrono::seconds(30));
    if (recovered.ok) {
        result.stderr_text += "\nStructor lock check completed. Git command was not retried.";
        return result;
    }
    result.code = recovered.code;
    result.stderr_text += "\n" + (recovered.code == 3 ? "Structor refused lock recovery: " + refusal_reason(recovered.stdout_text)
                                  : "Structor lock recovery failed: " +
                                        (recovered.code ? "exit " + std::to_string(*recovered.code) : recovered.stderr_text));
    return result;
}

} // namespace excubitor::process
