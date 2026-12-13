#include "supervisor/emergency.hpp"

#include "process/port_rules.hpp"
#include "supervisor/response.hpp"

#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>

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
