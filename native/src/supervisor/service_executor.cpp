#include "supervisor/service_executor.hpp"

#include "process/port_rules.hpp"
#include "supervisor/response.hpp"

#include <lapilli/text.hpp>

#include <exception>

namespace excubitor::supervisor {
namespace {

constexpr std::size_t kAuditTailChars = 500;

std::string string_field(const Json& object, const char* key) {
    const auto found = object.find(key);
    return found != object.end() && found->is_string() ? found->get<std::string>() : std::string();
}

bool is_disabled(const Json& service) {
    const auto found = service.find("disabled");
    return found != service.end() && found->is_boolean() && found->get<bool>();
}

const Json* find_service(const Json& catalog, const std::string& code) {
    const auto services = catalog.find("services");
    if (services == catalog.end() || !services->is_array()) return nullptr;
    for (const Json& service : *services) {
        if (string_field(service, "code") == code) return &service;
    }
    return nullptr;
}

/** String.prototype.slice(-n) in UTF-16 code units. */
std::string js_tail(const std::string& text, std::size_t count) {
    const std::u16string units = lapilli::text::to_utf16(text);
    if (units.size() <= count) return text;
    return lapilli::text::to_utf8(std::u16string_view(units).substr(units.size() - count));
}

std::string not_implemented(const std::string& what) { return what + " is not implemented in the native supervisor yet"; }

} // namespace

Json bound_control_result(const ControlResult& result) {
    const Truncated out = truncate_json_string(result.stdout_text, kOutputJsonBytes);
    const Truncated err = truncate_json_string(result.stderr_text, kOutputJsonBytes);
    const Truncated command = truncate_json_string(result.command, kCommandJsonBytes);
    Json value = Json::object();
    value["ok"] = result.ok;
    value["stdout"] = out.value;
    value["stderr"] = err.value;
    value["exit_code"] = result.exit_code;
    value["command"] = command.value;
    if (out.truncated) value["stdout_truncated"] = true;
    if (err.truncated) value["stderr_truncated"] = true;
    if (command.truncated) value["command_truncated"] = true;
    return value;
}

ServiceExecutor::ServiceExecutor(ServiceExecutorDeps deps) : deps_(std::move(deps)) {}

Json ServiceExecutor::execute(const Request& request) {
    const Json catalog = deps_.catalog();
    const Json* found = find_service(catalog, request.code);
    if (found == nullptr) {
        return failed_response(request.operation_id, "SERVICE_NOT_FOUND",
                               "service " + request.code + " is not in the catalog");
    }
    const Json& service = *found;
    const std::string code = string_field(service, "code");
    const std::string runtime = string_field(service, "runtime");

    if (request.action == "status") return status(request, service);
    if (is_disabled(service) && request.action != "stop") {
        return failed_response(request.operation_id, "SERVICE_DISABLED", "service " + code + " is disabled");
    }

    if (request.action == "kill-port" || request.action == "claude-port-fix") {
        if (runtime == "android") {
            return failed_response(request.operation_id, "OPERATION_FAILED",
                                   "Host port operations do not apply to Android services");
        }
        // An explicit stop intent: no automatic recovery may bring the process back behind it.
        deps_.registry->mark_stopped(code);
        EmergencyResult result;
        if (request.action == "kill-port") {
            std::optional<long long> port;
            if (request.parameters.is_object()) {
                const auto value = request.parameters.find("port");
                if (value != request.parameters.end() && value->is_number()) port = value->get<long long>();
            }
            result = kill_service_port(service, port, deps_.kill_port);
        } else {
            result.action = "claude-port-fix";
            result.code = code;
            const auto port = service.find("port");
            if (port != service.end() && port->is_number()) result.port = port->get<long long>();
            result.stderr_text = not_implemented("claude-port-fix");
        }
        Json payload = Json::object();
        payload["kind"] = "emergency-result";
        payload["value"] = bound_emergency_result(result);
        if (result.ok) return completed_response(request.operation_id, payload);
        const std::string message =
            result.stderr_text.empty() ? "service " + code + " " + request.action + " failed" : result.stderr_text;
        return failed_response(request.operation_id, "EMERGENCY_FAILED", message, payload);
    }

    const ControlResult result = control(service, request.action, request.actor);
    Json payload = Json::object();
    payload["kind"] = "control-result";
    payload["value"] = bound_control_result(result);
    if (result.ok) return completed_response(request.operation_id, payload);
    const std::string message =
        result.stderr_text.empty() ? "service " + code + " " + request.action + " failed" : result.stderr_text;
    return failed_response(request.operation_id, "CONTROL_FAILED", message, payload);
}

Json ServiceExecutor::status(const Request& request, const Json& service) {
    const std::string code = string_field(service, "code");
    const std::string runtime = string_field(service, "runtime");
    if (runtime == "android") {
        return failed_response(request.operation_id, "OPERATION_FAILED", not_implemented("Android status"));
    }
    Json payload = Json::object();
    payload["kind"] = "service-status";
    payload["code"] = code;
    payload["runtime"] = runtime;
    if (!process::is_local_process_runtime(runtime)) {
        payload["state"] = "unknown";
        payload["running"] = nullptr;
        payload["pid"] = nullptr;
        return completed_response(request.operation_id, payload);
    }
    const bool managed = deps_.registry->validate(code);
    const auto pid = deps_.registry->managed_pid(code);
    payload["state"] = managed ? "running" : "stopped";
    payload["running"] = managed;
    payload["pid"] = pid ? Json(*pid) : Json(nullptr);
    return completed_response(request.operation_id, payload);
}

ControlResult ServiceExecutor::control(const Json& service, const std::string& action, const std::string& actor) {
    const std::string code = string_field(service, "code");
    const std::string runtime = string_field(service, "runtime");
    ControlResult result;
    if (process::is_local_process_runtime(runtime)) {
        result = control_process(code, action);
    } else if (runtime == "android" || runtime == "docker-compose") {
        result.stderr_text = not_implemented(action + " for runtime=" + runtime);
        result.command = "(not implemented)";
    } else {
        result.stderr_text = "runtime=" + runtime + " control is not implemented in v0.1";
        result.command = "(not implemented)";
    }
    audit(code, action, actor, result);
    return result;
}

ControlResult ServiceExecutor::control_process(const std::string& code, const std::string& action) {
    ControlResult result;
    if (action != "stop") {
        result.stderr_text = not_implemented(action);
        result.command = action == "start" ? "spawn " + code : "restart " + code;
        return result;
    }
    result.command = "kill " + code;
    try {
        const bool ok = process::kill_service(*deps_.registry, code, deps_.stop);
        result.ok = ok;
        result.stdout_text = ok ? "stopped" : "not running";
        result.stderr_text = ok ? "" : "service " + code + " is not managed";
        result.exit_code = ok ? 0 : -1;
    } catch (const std::exception& error) {
        result.stderr_text = error.what();
    }
    return result;
}

void ServiceExecutor::audit(const std::string& code, const std::string& action, const std::string& actor,
                            const ControlResult& result) {
    if (deps_.database == nullptr) return;
    Json payload = Json::object();
    payload["ok"] = result.ok;
    payload["exit_code"] = result.exit_code;
    payload["command"] = result.command;
    payload["stdout_tail"] = js_tail(result.stdout_text, kAuditTailChars);
    payload["stderr_tail"] = js_tail(result.stderr_text, kAuditTailChars);
    try {
        deps_.database->run(
            "INSERT INTO audit_log (actor, action, target_type, target_id, payload) VALUES (?1, ?2, 'service', ?3, ?4)",
            {actor, "service." + action, code, lapilli::json::stringify(payload)});
    } catch (const std::exception& error) {
        // The lifecycle result is already real; an observability write must not turn it into a failure.
        deps_.log_error("control audit write failed for " + code + ": " + error.what());
    }
}

} // namespace excubitor::supervisor
