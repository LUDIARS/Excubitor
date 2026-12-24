// Domain: local-control
#include "supervisor/service_executor.hpp"

#include "process/port_rules.hpp"
#include "process/service_version.hpp"
#include "process/startup_env.hpp"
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
        begin_emergency(code);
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
            std::optional<std::string> prompt;
            if (request.parameters.is_object()) {
                const auto value = request.parameters.find("prompt");
                if (value != request.parameters.end() && value->is_string()) prompt = value->get<std::string>();
            }
            result = run_claude_port_fix(catalog, service, prompt, deps_.claude);
        }
        Json payload = Json::object();
        payload["kind"] = "emergency-result";
        payload["value"] = bound_emergency_result(result);
        if (result.ok) return completed_response(request.operation_id, payload);
        const std::string message =
            result.stderr_text.empty() ? "service " + code + " " + request.action + " failed" : result.stderr_text;
        return failed_response(request.operation_id, "EMERGENCY_FAILED", message, payload);
    }

    const ControlResult result = control(service, request.action, request.actor, request.built());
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
        return completed_response(request.operation_id, android_status(service, deps_.android));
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

ControlResult ServiceExecutor::control(const Json& service, const std::string& action, const std::string& actor, bool built) {
    const std::string code = string_field(service, "code");
    const std::string runtime = string_field(service, "runtime");
    ControlResult result;
    if (process::is_local_process_runtime(runtime)) {
        result = control_process(service, action, built);
    } else if (runtime == "android") {
        result = control_android(service, action, deps_.android);
    } else if (runtime == "docker-compose") {
        result = control_compose(service, action);
    } else {
        result.stderr_text = "runtime=" + runtime + " control is not implemented in v0.1";
        result.command = "(not implemented)";
    }
    audit(code, action, actor, result);
    return result;
}

ControlResult ServiceExecutor::control_process(const Json& service, const std::string& action, bool built) {
    const std::string code = string_field(service, "code");
    if (action == "stop") return stop(code);
    if (deps_.manager == nullptr || !deps_.inject_env || !deps_.build) {
        ControlResult result;
        result.stderr_text = not_implemented(action);
        result.command = action == "start" ? "spawn " + code : "restart " + code;
        return result;
    }
    return action == "start" ? start(service, built) : restart(service, built);
}

ControlResult ServiceExecutor::control_compose(const Json& service, const std::string& action) {
    process::EnvList env;
    if (action == "start" || action == "restart") {
        try {
            if (!deps_.inject_env) throw std::runtime_error(not_implemented("resolveInjectEnv"));
            env = deps_.inject_env(service);
            const std::string version = deps_.version ? deps_.version(service) : process::service_runtime_version(service);
            process::set_env(env, "EXCUBITOR_SERVICE_VERSION", version);
            process::set_env(env, "VITE_EXCUBITOR_SERVICE_VERSION", version);
            const auto infisical = deps_.infisical ? deps_.infisical(service) : std::nullopt;
            process::assert_startup_env(service, infisical, [&env](const std::string& name) { return process::lookup_env(env, name); });
        } catch (const std::exception& error) {
            ControlResult result;
            result.stderr_text = error.what();
            result.command = "resolveStartupEnv";
            return result;
        }
    }
    return control_docker_compose(service, action, env, deps_.compose);
}

ControlResult ServiceExecutor::stop(const std::string& code) {
    ControlResult result;
    result.command = "kill " + code;
    try {
        const bool ok = deps_.manager != nullptr ? deps_.manager->kill_service(code)
                                                 : process::kill_service(*deps_.registry, code, deps_.stop);
        result.ok = ok;
        result.stdout_text = ok ? "stopped" : "not running";
        result.stderr_text = ok ? "" : "service " + code + " is not managed";
        result.exit_code = ok ? 0 : -1;
    } catch (const std::exception& error) {
        result.stderr_text = error.what();
    }
    return result;
}

std::optional<ControlResult> ServiceExecutor::prepare_env(const Json& service, process::EnvList& env) {
    try {
        env = deps_.inject_env(service);
        const auto infisical = deps_.infisical ? deps_.infisical(service) : std::nullopt;
        process::assert_startup_env(service, infisical, [&env](const std::string& name) { return process::lookup_env(env, name); });
        return std::nullopt;
    } catch (const std::exception& error) {
        ControlResult result;
        result.stderr_text = error.what();
        result.command = "resolveStartupEnv";
        return result;
    }
}

namespace {

process::ServiceBuildResult built_already() {
    process::ServiceBuildResult build;
    build.result.ok = true;
    build.result.code = 0;
    build.command = "(built by the caller)";
    build.skipped = true;
    return build;
}

ControlResult build_failure(const process::ServiceBuildResult& build) {
    ControlResult result;
    result.stdout_text = build.result.stdout_text;
    result.stderr_text = build.result.stderr_text;
    result.exit_code = build.result.code.value_or(-1);
    result.command = build.command;
    return result;
}

} // namespace

void ServiceExecutor::begin_emergency(const std::string& code) {
    std::lock_guard lock(mutex_);
    ++emergencies_[code];
}

std::uint64_t ServiceExecutor::emergencies(const std::string& code) const {
    std::lock_guard lock(mutex_);
    const auto found = emergencies_.find(code);
    return found == emergencies_.end() ? 0 : found->second;
}

ControlResult ServiceExecutor::start(const Json& service, bool built) {
    const std::string code = string_field(service, "code");
    const std::string command = "spawn " + string_field(service, "runtime") + ":" + code;
    process::ProcessRegistry& registry = *deps_.registry;
    registry.wait_for_pending_spawn(code);
    if (registry.validate(code)) return {true, "already running", "", 0, "(noop)"};
    const std::uint64_t generation = registry.set_desired(code, process::ProcessRegistry::DesiredState::running);
    process::EnvList env;
    if (auto failure = prepare_env(service, env)) {
        registry.mark_stopped(code);
        return *failure;
    }
    const process::ServiceBuildResult build = built ? built_already() : deps_.build(service, "manual-start");
    if (!build.result.ok) {
        registry.mark_stopped(code);
        return build_failure(build);
    }
    process::SpawnOptions options;
    options.env = env;
    options.expected_generation = generation;
    try {
        const process::SpawnedProcess spawned = deps_.manager->spawn_service(service, options);
        return {true, std::string(build.skipped ? "" : "build ok\n") + "spawned pid=" + std::to_string(spawned.pid), "", 0, command};
    } catch (const std::exception& error) {
        registry.mark_stopped(code);
        const std::string message = error.what();
        return {false, "", message.empty() ? "start failed" : message, -1, command};
    }
}

ControlResult ServiceExecutor::restart(const Json& service, bool built) {
    const std::string code = string_field(service, "code");
    const std::string command = "restart " + code;
    process::ProcessRegistry& registry = *deps_.registry;
    const std::uint64_t emergencies_before = emergencies(code);
    registry.cancel_restart(code);
    registry.wait_for_pending_spawn(code);
    process::EnvList env;
    if (auto failure = prepare_env(service, env)) return *failure;
    const process::ServiceBuildResult build = built ? built_already() : deps_.build(service, "manual-restart");
    if (!build.result.ok) return build_failure(build);
    const ControlResult overtaken{false, "", "service " + code + " was stopped by an emergency action during the restart", -1, command};
    if (emergencies(code) != emergencies_before) return overtaken;
    if (registry.validate(code)) {
        try {
            if (!deps_.manager->kill_service(code)) return {false, "", "service " + code + " stopped before restart", -1, command};
        } catch (const std::exception& error) {
            return {false, "", error.what(), -1, command};
        }
    }
    const std::uint64_t generation = registry.set_desired(code, process::ProcessRegistry::DesiredState::running);
    // An emergency from here on makes the generation an old one, and the start refuses it.
    if (emergencies(code) != emergencies_before) {
        registry.mark_stopped(code);
        return overtaken;
    }
    process::SpawnOptions options;
    options.env = env;
    options.expected_generation = generation;
    try {
        const process::SpawnedProcess spawned = deps_.manager->spawn_service(service, options);
        return {true, std::string(build.skipped ? "" : "build ok\n") + "restarted pid=" + std::to_string(spawned.pid), "", 0, command};
    } catch (const std::exception& error) {
        registry.mark_stopped(code);
        const std::string message = error.what();
        return {false, "", message.empty() ? "restart failed" : message, -1, command};
    }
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
