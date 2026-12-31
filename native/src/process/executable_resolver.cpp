// Domain: service-startup
#include "process/executable_resolver.hpp"

#include "common/node_path.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <filesystem>

namespace excubitor::process {
namespace {

constexpr char kDefaultPathExt[] = ".COM;.EXE;.BAT;.CMD";

std::string lower(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string trim(const std::string& text) {
    const auto space = [](unsigned char c) { return std::isspace(c) != 0; };
    auto begin = std::find_if_not(text.begin(), text.end(), space);
    auto end = std::find_if_not(text.rbegin(), text.rend(), space).base();
    return begin < end ? std::string(begin, end) : std::string();
}

std::vector<std::string> split(const std::string& text, char delimiter) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t end = text.find(delimiter, start);
        parts.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return parts;
}

/** path.win32.basename. */
std::string base_name(const std::string& path) {
    const std::size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

/** path.win32.extname: from the last dot of the base name, unless that dot starts it. */
std::string ext_name(const std::string& path) {
    const std::string base = base_name(path);
    const std::size_t dot = base.rfind('.');
    if (dot == std::string::npos || dot == 0) return {};
    return base.substr(dot);
}

// This resolver is entered only with windows=true, including injected PATH tests on POSIX.
#ifdef _WIN32
bool win_absolute(const std::string& path) { return node_path::is_absolute(path); }
std::string win_join(const std::string& root, const std::string& item) { return node_path::join(root, item); }
#else
bool win_absolute(const std::string& path) {
    const auto sep = [](char c) { return c == '/' || c == '\\'; };
    return (!path.empty() && sep(path.front())) ||
           (path.size() >= 3 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':' && sep(path[2]));
}

std::string win_join(const std::string& root, const std::string& item) {
    std::string path = win_absolute(item) ? item : root + "\\" + item;
    std::replace(path.begin(), path.end(), '\\', '/');
    const bool unc = path.starts_with("//");
    path = std::filesystem::path(path).lexically_normal().generic_string();
    if (unc) path.insert(0, "/");
    std::replace(path.begin(), path.end(), '/', '\\');
    return path;
}
#endif

std::string win_resolve(const std::string& root, const std::string& item) {
#ifdef _WIN32
    return node_path::resolve(root, item);
#else
    return win_join(root, item);
#endif
}

/** npm / npx batch shims that can be replaced by node.exe + the bundled CLI script. */
const std::map<std::string, std::string>& node_cli_shims() {
    static const std::map<std::string, std::string> shims{
        {"npm.cmd", "node_modules\\npm\\bin\\npm-cli.js"},
        {"npx.cmd", "node_modules\\npm\\bin\\npx-cli.js"},
    };
    return shims;
}

std::optional<ResolvedCommand> resolve_node_cli_shim(const std::string& candidate, const ResolveOptions& options) {
    const auto found = node_cli_shims().find(lower(base_name(candidate)));
    if (found == node_cli_shims().end()) return std::nullopt;
    const std::string shim_dir = node_path::win32_dirname(candidate);
    const std::string node_exe = win_join(shim_dir, "node.exe");
    if (!options.is_file(node_exe)) return std::nullopt;
    std::vector<std::string> cli_candidates;
    if (const auto app_data = options.env("APPDATA"); app_data && !app_data->empty()) {
        cli_candidates.push_back(win_join(win_join(*app_data, "npm"), found->second));
    }
    cli_candidates.push_back(win_join(shim_dir, found->second));
    for (const std::string& cli : cli_candidates) {
        if (options.is_file(cli)) return ResolvedCommand{node_exe, false, {cli}};
    }
    return std::nullopt;
}

std::vector<std::string> candidate_paths(const std::string& command, const ResolveOptions& options,
                                         const std::vector<std::string>& extensions) {
    std::vector<std::string> bases;
    if (command.find('/') != std::string::npos || command.find('\\') != std::string::npos ||
        win_absolute(command)) {
        bases.push_back(win_absolute(command) ? command : win_resolve(options.cwd, command));
    } else {
        std::vector<std::string> roots{options.cwd};
        for (std::string entry : split(options.env("PATH").value_or(""), ';')) {
            entry = trim(entry);
            if (!entry.empty() && entry.front() == '"') entry.erase(0, 1);
            if (!entry.empty() && entry.back() == '"') entry.pop_back();
            if (!entry.empty()) roots.push_back(win_resolve(options.cwd, entry));
        }
        for (const std::string& root : roots) bases.push_back(win_join(root, command));
    }
    std::vector<std::string> out;
    const bool explicit_extension = !ext_name(command).empty();
    for (const std::string& base : bases) {
        if (explicit_extension) {
            out.push_back(base);
            continue;
        }
        for (const std::string& extension : extensions) out.push_back(base + extension);
    }
    return out;
}

} // namespace

ResolvedCommand resolve_executable(const std::string& command, const ResolveOptions& options) {
    if (!options.windows) return {command, false, {}};
    std::vector<std::string> extensions;
    for (const std::string& entry : split(options.env("PATHEXT").value_or(kDefaultPathExt), ';')) {
        const std::string extension = lower(trim(entry));
        if (!extension.empty()) extensions.push_back(extension);
    }
    for (const std::string& candidate : candidate_paths(command, options, extensions)) {
        if (!options.is_file(candidate)) continue;
        if (auto via_node = resolve_node_cli_shim(candidate, options)) return *via_node;
        const std::string extension = lower(ext_name(candidate));
        const bool requires_shell = extension == ".cmd" || extension == ".bat";
        // With shell, cmd.exe gets the original token: a path with spaces would be cut at the first one.
        return {requires_shell ? command : candidate, requires_shell, {}};
    }
    return {command, true, {}};
}

} // namespace excubitor::process
