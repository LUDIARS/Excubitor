// Domain: service-startup
#include "process/launch_plan.hpp"

#include "common/node_path.hpp"
#include "process/native_exec.hpp"
#include "process/port_rules.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <regex>
#include <utility>

namespace excubitor::process {
namespace {

std::optional<std::string> string_field(const lapilli::Json& object, const char* key) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_string()) return std::nullopt;
    return found->get<std::string>();
}

std::string code_of(const lapilli::Json& service) { return string_field(service, "code").value_or(""); }

std::vector<std::string> lines_of(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (true) {
        const std::size_t end = text.find('\n', start);
        std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return lines;
}

/** String.prototype.trim for the ASCII whitespace these files hold. */
std::string trim(const std::string& text) {
    const char* space = " \t\r\n\f\v";
    const std::size_t begin = text.find_first_not_of(space);
    if (begin == std::string::npos) return {};
    return text.substr(begin, text.find_last_not_of(space) - begin + 1);
}

std::string lower_ascii(std::string text) {
    for (char& c : text) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return text;
}

/** stripComments: drop empty lines and #, ::, rem comment lines. */
std::string strip_comments(const std::string& input) {
    std::string out;
    for (const std::string& raw : lines_of(input)) {
        const std::string line = trim(raw);
        if (line.empty() || line[0] == '#' || line.rfind("::", 0) == 0 || lower_ascii(line).rfind("rem ", 0) == 0) continue;
        if (!out.empty()) out += '\n';
        out += line;
    }
    return out;
}

const std::vector<std::pair<std::regex, std::string>>& hot_reload_patterns() {
    static const std::vector<std::pair<std::regex, std::string>> patterns = [] {
        const auto flags = std::regex::ECMAScript | std::regex::icase;
        return std::vector<std::pair<std::regex, std::string>>{
            {std::regex(R"(\b(?:npm|pnpm|yarn|bun)\s+(?:run\s+)?(?:dev(?:[:_-][a-z0-9_-]+)?|start:dev)\b)", flags),
             "npm/pnpm/yarn/bun dev"},
            {std::regex(R"(\b(?:vite|next|nuxt|astro|svelte-kit)\s+(?:dev\b|--host\b|--port\b|$))", flags), "frontend dev server"},
            {std::regex(R"(\bwebpack\s+serve\b)", flags), "webpack serve"},
            {std::regex(R"(\bwebpack-dev-server\b)", flags), "webpack-dev-server"},
            {std::regex(R"(\btsx\s+watch\b)", flags), "tsx watch"},
            {std::regex(R"(\bnode\s+--watch(?:=|\b))", flags), "node --watch"},
            {std::regex(R"(\bnodemon\b)", flags), "nodemon"},
            {std::regex(R"(\bdotnet\s+watch\b)", flags), "dotnet watch"},
            {std::regex(R"(\bcargo\s+watch\b)", flags), "cargo watch"},
            {std::regex(R"(\btauri\s+dev\b)", flags), "tauri dev"},
            {std::regex(R"(\bwatchexec\b)", flags), "watchexec"},
            {std::regex(R"(\bair\b)", flags), "air"},
        };
    }();
    return patterns;
}

const char* source_name(HotReloadSource::Kind kind) {
    switch (kind) {
    case HotReloadSource::Kind::command:
        return "command";
    case HotReloadSource::Kind::dev_process_md:
        return "dev-process-md";
    case HotReloadSource::Kind::start_script:
        return "start_script";
    }
    return "command";
}

/** detectHotReload: the marker, reading the start_script when that is the source. */
std::optional<std::string> detect_hot_reload(const HotReloadSource& source) {
    if (source.kind != HotReloadSource::Kind::start_script) return detect_hot_reload_command(source.text);
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(source.text), 16u << 20);
    if (read.status != lapilli::fs::ReadStatus::ok) {
        // Node: `uninspectable start_script (<readFile's message>)`; the reason is ours.
        return "uninspectable start_script (" + (read.error.empty() ? std::string("unreadable") : read.error) + ")";
    }
    return detect_hot_reload_command(lapilli::text::sanitize_utf8(read.bytes));
}

} // namespace

std::vector<std::string> split_command(const std::string& input) {
    static const std::regex word(R"((?:[^\s"]+|"[^"]*")+)");
    std::vector<std::string> out;
    for (auto it = std::sregex_iterator(input.begin(), input.end(), word); it != std::sregex_iterator(); ++it) {
        std::string token = it->str();
        if (!token.empty() && token.front() == '"') token.erase(0, 1);
        if (!token.empty() && token.back() == '"') token.pop_back();
        out.push_back(std::move(token));
    }
    if (out.empty()) out.push_back(input);
    return out;
}

std::string dev_process_command_from_text(const std::string& text, const std::string& cwd) {
    static const std::regex block(R"(```(?:bash|sh)\s*\n([\s\S]*?)```)");
    std::smatch match;
    if (!std::regex_search(text, match, block)) throw LaunchError("dev-process.md in " + cwd + " has no bash code block");
    for (const std::string& raw : lines_of(match[1].str())) {
        const std::string line = trim(raw);
        if (!line.empty() && line[0] != '#') return line;
    }
    throw LaunchError("dev-process.md in " + cwd + " bash block has no command");
}

std::string resolve_dev_process_command(const std::string& cwd) {
    const std::string path = node_path::resolve(cwd, "dev-process.md");
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), 16u << 20);
    if (read.status != lapilli::fs::ReadStatus::ok) {
        throw LaunchError("cannot read " + path + (read.error.empty() ? std::string() : ": " + read.error));
    }
    return dev_process_command_from_text(lapilli::text::sanitize_utf8(read.bytes), cwd);
}

std::optional<std::string> detect_hot_reload_command(const std::string& input) {
    static const std::regex spaces(R"(\s+)");
    const std::string normalized = trim(std::regex_replace(strip_comments(input), spaces, " "));
    if (normalized.empty()) return std::nullopt;
    for (const auto& [pattern, marker] : hot_reload_patterns()) {
        if (std::regex_search(normalized, pattern)) return marker;
    }
    return std::nullopt;
}

void assert_hot_reload_allowed(const lapilli::Json& service, const HotReloadSource& source, bool allow_hot_reload) {
    const auto allow = service.find("allow_hot_reload");
    if (allow_hot_reload || (allow != service.end() && allow->is_boolean() && allow->get<bool>())) return;
    const auto marker = detect_hot_reload(source);
    if (!marker) return;
    throw LaunchError("hot reload is disabled for service " + code_of(service) + "; " + source_name(source.kind) +
                      " matches " + *marker +
                      ". Set allow_hot_reload: true in the owning repository's excubitor.catalog.yaml or use a "
                      "non-watch start command.");
}

LaunchPlan plan_launch(const lapilli::Json& service) {
    const std::string code = code_of(service);
    const std::string runtime = string_field(service, "runtime").value_or("");
    if (!is_local_process_runtime(runtime)) throw LaunchError("spawnService: unsupported runtime " + runtime);
    const auto start_script = string_field(service, "start_script");
    const auto exec = string_field(service, "exec");
    const auto cwd = string_field(service, "cwd");

    LaunchPlan plan;
    if (runtime == "native") {
        // Started as it is: no start_script, no shell, no PATH search (process/native_exec.hpp).
        if (!cwd || cwd->empty()) throw LaunchError("service " + code + " has no cwd");
        if (!exec || exec->empty()) throw LaunchError("service " + code + " has no exec");
        plan.command = resolve_native_exec(*cwd, *exec);
        const auto args = service.find("exec_args");
        if (args != service.end() && args->is_array()) {
            for (const auto& arg : *args) {
                if (arg.is_string()) plan.args.push_back(arg.get<std::string>());
            }
        }
        std::string joined = plan.command;
        for (const std::string& arg : plan.args) joined += " " + arg;
        plan.hot_reload = {HotReloadSource::Kind::command, joined};
    } else if (runtime != "app" && start_script && !start_script->empty()) {
        plan.command = *start_script;
        plan.hot_reload = {HotReloadSource::Kind::start_script, *start_script};
    } else if (runtime == "app") {
        if (!exec || exec->empty()) throw LaunchError("service " + code + " has no exec");
        plan.command = *exec;
        const auto args = service.find("exec_args");
        if (args != service.end() && args->is_array()) {
            for (const auto& arg : *args) {
                if (arg.is_string()) plan.args.push_back(arg.get<std::string>());
            }
        }
        std::string joined = plan.command;
        for (const std::string& arg : plan.args) joined += " " + arg;
        plan.hot_reload = {HotReloadSource::Kind::command, joined};
    } else if (runtime == "node" || runtime == "python") {
        if (!cwd || cwd->empty()) throw LaunchError("service " + code + " has no cwd");
        const auto command = string_field(service, "command");
        if (!command || command->empty()) throw LaunchError("service " + code + " has no command");
        std::vector<std::string> parts = split_command(*command);
        if (parts.front().empty()) throw LaunchError("service " + code + " command is empty");
        plan.command = parts.front();
        plan.args.assign(parts.begin() + 1, parts.end());
        plan.hot_reload = {HotReloadSource::Kind::command, *command};
    } else {
        if (!cwd || cwd->empty()) throw LaunchError("service " + code + " has no cwd");
        const std::string parsed = resolve_dev_process_command(*cwd);
        std::vector<std::string> parts = split_command(parsed);
        if (parts.front().empty()) throw LaunchError("service " + code + " command is empty");
        plan.command = parts.front();
        plan.args.assign(parts.begin() + 1, parts.end());
        plan.hot_reload = {HotReloadSource::Kind::dev_process_md, parsed};
    }

    if (cwd) {
        plan.cwd = *cwd;
    } else if (runtime == "app" && exec && !exec->empty()) {
        plan.cwd = node_path::dirname(*exec);
    } else if (start_script && !start_script->empty()) {
        plan.cwd = node_path::dirname(*start_script);
    }
    return plan;
}

} // namespace excubitor::process
