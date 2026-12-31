// Domain: local-control
#include "supervisor/emergency.hpp"

#include "common/env.hpp"
#include "process/port_rules.hpp"
#include "supervisor/response.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <system_error>

namespace excubitor::supervisor {
namespace {

std::string trim(std::string_view text) {
    const auto space = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v'; };
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
    while (!text.empty() && space(text.back())) text.remove_suffix(1);
    return std::string(text);
}

std::string join(const std::vector<std::string>& parts) {
    std::string out;
    for (const std::string& part : parts) {
        if (!out.empty()) out += '\n';
        out += part;
    }
    return out;
}

std::string code_of(const Json& service) {
    const auto found = service.find("code");
    return found != service.end() && found->is_string() ? found->get<std::string>() : std::string();
}

EmergencyResult kill_port_result(const std::string& code, std::optional<long long> port, std::string stdout_text,
                                 std::string stderr_text, bool ok) {
    EmergencyResult result;
    result.ok = ok;
    result.action = "kill-port";
    result.code = code;
    result.port = port;
    result.stdout_text = std::move(stdout_text);
    result.stderr_text = std::move(stderr_text);
    return result;
}

} // namespace

KillPortDeps default_kill_port_deps() {
    KillPortDeps deps;
    deps.listeners = [] { return process::list_listeners(); };
    deps.kill = [](long long pid) {
        lapilli::process::Spec spec;
#ifdef _WIN32
        spec.argv = {"taskkill", "/PID", std::to_string(pid), "/T", "/F"};
#else
        spec.argv = {"kill", "-TERM", std::to_string(pid)};
#endif
        spec.timeout = std::chrono::milliseconds(15000);
        const lapilli::process::Result run = lapilli::process::run(spec);
        KillOutcome outcome;
        outcome.ok = !run.spawn_error && !run.timed_out && run.exit_code == 0;
        outcome.stdout_text = lapilli::text::sanitize_utf8(run.out);
        outcome.stderr_text = lapilli::text::sanitize_utf8(run.err);
        if (!run.spawn_error && !run.timed_out && run.exit_code >= 0) outcome.exit_code = run.exit_code;
        return outcome;
    };
    return deps;
}

EmergencyResult kill_service_port(const Json& service, std::optional<long long> port_override, const KillPortDeps& deps) {
    const std::string code = code_of(service);
    std::optional<long long> target = port_override;
    if (!target) {
        const auto port = service.find("port");
        if (port != service.end() && port->is_number()) target = port->get<long long>();
    }
    if (!target) return kill_port_result(code, std::nullopt, "", "service has no port", false);

    const auto declared = process::managed_ports_for_service(service);
    const bool is_declared = std::any_of(declared.begin(), declared.end(),
                                         [&](const process::ManagedPort& entry) { return entry.port == *target; });
    if (!is_declared) {
        return kill_port_result(code, target, "",
                                "port " + std::to_string(*target) + " is not declared for service " + code, false);
    }
    // tailscaled forwarding a tailscale_serve service is not the service's process.
    const auto listeners = process::listeners_for_service(service, deps.listeners());
    const auto listener = std::find_if(listeners.begin(), listeners.end(),
                                       [&](const process::PortListener& entry) { return entry.port == *target; });
    const std::vector<long long> pids = listener == listeners.end() ? std::vector<long long>{} : listener->pids;
    if (pids.empty()) return kill_port_result(code, target, "no listener found", "", true);

    std::vector<std::string> outputs;
    std::vector<std::string> errors;
    for (long long pid : pids) {
        const KillOutcome outcome = deps.kill(pid);
        const std::string out = trim(outcome.stdout_text);
        if (!out.empty()) outputs.push_back(out);
        const std::string err = trim(outcome.stderr_text);
        if (!outcome.ok || !err.empty()) {
            const std::string exit = outcome.exit_code ? std::to_string(*outcome.exit_code) : "null";
            errors.push_back("pid " + std::to_string(pid) + ": " + (err.empty() ? "exit " + exit : err));
        }
    }
    EmergencyResult result = kill_port_result(
        code, target, outputs.empty() ? "killed " + std::to_string(pids.size()) + " process(es)" : join(outputs),
        join(errors), errors.empty());
    result.pids = pids;
    return result;
}

namespace {

constexpr std::size_t kMaxCliOutput = 64 * 1024;
constexpr std::chrono::milliseconds kClaudePortFixTimeout{120000};

std::string optional_text(const Json& value, const char* key) {
    const auto found = value.find(key);
    return found != value.end() && found->is_string() ? found->get<std::string>() : std::string();
}

/** `${value ?? fallback}` for a catalog field that is a string or a number. */
std::string field_or(const Json& value, const char* key, const std::string& fallback) {
    const auto found = value.find(key);
    if (found == value.end() || found->is_null()) return fallback;
    if (found->is_string()) return found->get<std::string>();
    return lapilli::json::stringify(*found);
}

/** appendBounded: the last 64 Ki of the output. */
std::string bounded_tail(const std::string& output) {
    const std::string text = output.size() <= kMaxCliOutput ? output : output.substr(output.size() - kMaxCliOutput);
    return lapilli::text::sanitize_utf8(text);
}

/** resolveBashPath (Windows): the first existing common install, else Git for Windows' default. */
std::string default_bash_path() {
    if (const auto configured = env::get("CLAUDE_CODE_GIT_BASH_PATH")) return *configured;
#ifdef _WIN32
    const std::string home = env::get("USERPROFILE").value_or("");
    const std::vector<std::string> candidates{
        "C:\\Program Files\\Git\\bin\\bash.exe",
        "C:\\Program Files (x86)\\Git\\bin\\bash.exe",
        home + "\\AppData\\Local\\Atlassian\\SourceTree\\git_local\\usr\\bin\\bash.exe",
        home + "\\AppData\\Local\\Atlassian\\SourceTree\\git_local\\bin\\bash.exe",
        home + "\\AppData\\Local\\Programs\\Git\\bin\\bash.exe",
        "C:\\msys64\\usr\\bin\\bash.exe",
    };
    for (const std::string& candidate : candidates) {
        std::error_code error;
        if (std::filesystem::exists(lapilli::fs::from_utf8(candidate), error)) return candidate;
    }
    return "C:\\Program Files\\Git\\bin\\bash.exe";
#else
    return "/bin/bash";
#endif
}

} // namespace

ClaudeCliDeps default_claude_cli_deps() {
    ClaudeCliDeps deps;
    deps.cli = env::get("CLAUDE_CLI_PATH").value_or("claude");
    deps.bash_path = default_bash_path();
    std::error_code error;
    const auto cwd = std::filesystem::current_path(error);
    deps.process_cwd = error ? "." : lapilli::fs::to_utf8(cwd);
    return deps;
}

std::string build_port_fix_prompt(const Json& catalog, const Json& service, const std::optional<std::string>& extra_prompt) {
    const auto project_of = [](const Json& entry) {
        const std::string project = optional_text(entry, "project_code");
        const auto found = entry.find("project_code");
        return found != entry.end() && found->is_string() ? project : optional_text(entry, "code");
    };
    const std::string project = project_of(service);
    std::vector<std::string> siblings;
    const auto services = catalog.find("services");
    if (services != catalog.end() && services->is_array()) {
        for (const Json& entry : *services) {
            if (project_of(entry) != project) continue;
            siblings.push_back(field_or(entry, "component", "service") + " " + optional_text(entry, "code") +
                               " port=" + field_or(entry, "port", "-") + " runtime=" + field_or(entry, "runtime", "undefined"));
        }
    }
    const std::string sibling_text = join(siblings);
    const std::vector<std::string> lines{
        "You are an operations assistant invoked by Excubitor for a local emergency workaround.",
        "Goal: unblock local development by stopping only the process that is incorrectly occupying the target service port.",
        "",
        "Target service: " + code_of(service) + " (" + field_or(service, "name", "undefined") + ")",
        "Target project: " + project,
        "Target component: " + field_or(service, "component", "-"),
        "Target port: " + field_or(service, "port", "-"),
        "",
        "Project services:",
        sibling_text.empty() ? "- none" : sibling_text,
        "",
        "Rules:",
        "- You may inspect local processes and ports.",
        "- You may kill only processes that are listening on the target port or clearly belong to the target service.",
        "- Do not edit files, run git commands, install packages, or kill unrelated infrastructure processes.",
        "- Print the commands you ran and the final result.",
        extra_prompt && !extra_prompt->empty() ? "\nOperator note:\n" + *extra_prompt : "",
    };
    return join(lines);
}

EmergencyResult run_claude_port_fix(const Json& catalog, const Json& service, const std::optional<std::string>& extra_prompt,
                                    const ClaudeCliDeps& deps) {
    const std::string prompt = build_port_fix_prompt(catalog, service, extra_prompt);
    std::string cwd = optional_text(service, "cwd");
    if (cwd.empty()) {
        const std::string compose_file = optional_text(service, "compose_file");
        cwd = compose_file.empty() ? deps.process_cwd
                                   : lapilli::fs::to_utf8(lapilli::fs::from_utf8(compose_file).parent_path());
        if (cwd.empty()) cwd = ".";
    }

    lapilli::process::Spec spec;
    spec.argv = {deps.cli, "-p"};
    spec.cwd = lapilli::fs::from_utf8(cwd);
    spec.env = {{"CLAUDE_CODE_GIT_BASH_PATH", deps.bash_path}};
    spec.stdin_data = prompt;
    spec.timeout = kClaudePortFixTimeout;
    spec.max_stdout = 32u << 20;
    spec.max_stderr = kMaxCliOutput;
    spec.stderr_tail_only = true;
    const lapilli::process::Result run = deps.run ? deps.run(spec) : lapilli::process::run(spec);

    EmergencyResult result;
    result.action = "claude-port-fix";
    result.code = code_of(service);
    const auto port = service.find("port");
    if (port != service.end() && port->is_number()) result.port = port->get<long long>();
    result.prompt = prompt;
    result.stdout_text = bounded_tail(run.out);
    std::string stderr_text = bounded_tail(run.err);
    int exit_code = run.exit_code;
    if (run.spawn_error) {
        exit_code = -1;
        stderr_text += "\nspawn error: spawn " + deps.cli + " " + run.spawn_error->errno_name;
    }
    result.ok = exit_code == 0 && !run.timed_out;
    result.stderr_text = !stderr_text.empty() ? stderr_text : result.ok ? "" : "claude exited " + std::to_string(exit_code);
    return result;
}

Json bound_emergency_result(const EmergencyResult& result) {
    const Truncated out = truncate_json_string(result.stdout_text, kOutputJsonBytes);
    const Truncated err = truncate_json_string(result.stderr_text, kOutputJsonBytes);
    Json value = Json::object();
    value["ok"] = result.ok;
    value["action"] = result.action;
    value["code"] = result.code;
    value["port"] = result.port ? Json(*result.port) : Json(nullptr);
    value["pids"] = Json::array();
    for (long long pid : result.pids) value["pids"].push_back(pid);
    value["stdout"] = out.value;
    value["stderr"] = err.value;
    std::optional<Truncated> prompt;
    if (result.prompt) {
        prompt = truncate_json_string(*result.prompt, kCommandJsonBytes);
        value["prompt"] = prompt->value;
    }
    if (out.truncated) value["stdout_truncated"] = true;
    if (err.truncated) value["stderr_truncated"] = true;
    if (prompt && prompt->truncated) value["prompt_truncated"] = true;
    return value;
}

} // namespace excubitor::supervisor
