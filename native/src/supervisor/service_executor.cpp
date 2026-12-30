#include "common/local_redis.hpp"
#include "common/startup_diagnostic.hpp"
#include "process/launch_plan.hpp"
// Domain: local-control
#include "supervisor/service_executor.hpp"

#include "common/json_fields.hpp"
#include "process/git_head.hpp"
#include "process/launch_credential.hpp"
#include "process/port_guard.hpp"
#include "process/port_rules.hpp"
#include "process/service_version.hpp"
#include "process/startup_env.hpp"
#include "supervisor/response.hpp"
#include "vault/vault_inject.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <exception>
#include <utility>

namespace excubitor::supervisor {
namespace {

constexpr std::size_t kAuditTailChars = 500;
constexpr std::size_t kUnitTailChars = 4000;
constexpr std::chrono::milliseconds kHealthInterval{2'000};
constexpr std::chrono::milliseconds kHealthDeadline{120'000};
constexpr int kHealthPasses = 3;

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

// Telling an operation's units, when someone follows it.
void started(UnitLog* units, const char* name) {
    if (units != nullptr) units->start(name);
}
void succeeded(UnitLog* units, const char* name, std::optional<Json> result = std::nullopt, const char* effect = "none") {
    if (units != nullptr) units->succeed(name, std::move(result), effect);
}
void failed(UnitLog* units, const char* name, UnitFailure failure) {
    if (units != nullptr) units->fail(name, std::move(failure));
}

/** The unit under way, or else the next one, failed for a reason it did not name. */
void fail_open_unit(UnitLog& units) {
    for (const auto& unit : units.units()) {
        if (unit.finished_at) continue;
        units.fail(unit.name, {unit.name == "stop-process" ? "stop-failed" : unit.name == "spawn" ? "spawn-failed" : "interrupted", true, unit.started_at ? "unknown" : "none"});
        return;
    }
}

// Do not persist a child command, stdout, stderr or exception text in a
// native launch failure. Missing names are the only permitted detail.
ControlResult startup_failure(const std::string& stage, const std::string& names={},long long status=-1) {
    return {false,"",names.empty() ? stage : stage+": "+names,status,"startup/"+stage};
}

ControlResult environment_failure(const std::string& code,const std::exception& error) {
    const std::string_view reason=error.what();
    if (reason=="runtime injection denied" || reason=="runtime credential denied" ||
        reason=="vault_authorization_revoked" || reason=="vault_source_not_authorized")
        return startup_failure("authorization");
    for (const char* label:{" missing required env: "," uses Vault values that are not set: ",
                            " missing required Vault bindings or values: "}) {
        const auto prefix="service "+code+label;
        if (!reason.starts_with(prefix)) continue;
        const auto names=reason.substr(prefix.size());
        if (names.size()<=1024 && names.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789, ")==names.npos)
            return startup_failure("env-missing",std::string(names));
        return startup_failure("env-missing");
    }
    return startup_failure("vault-unavailable");
}

ControlResult process_failure(const std::exception& error) {
    if (dynamic_cast<const process::LaunchError*>(&error)) return startup_failure("executable");
    if (dynamic_cast<const process::PortGuardError*>(&error)) return startup_failure("port-in-use");
    if (dynamic_cast<const process::LaunchCredentialError*>(&error) ||
        std::string_view(error.what())=="runtime credential denied" ||
        std::string_view(error.what())=="runtime injection denied") return startup_failure("authorization");
    if (dynamic_cast<const process::SpawnError*>(&error) && std::string_view(error.what())=="executable loader unavailable")
        return startup_failure("dependency");
    return startup_failure("spawn");
}

UnitFailure env_failure(const std::exception& error) {
    const std::string_view reason=error.what();
    if (reason=="runtime injection denied" || reason=="runtime credential denied")
        return {"runtime-denied",false,"none"};
    const bool missing = dynamic_cast<const vault::MissingValuesError*>(&error) != nullptr || dynamic_cast<const process::StartupEnvError*>(&error) != nullptr;
    return {missing ? "env-missing" : "vault-unavailable", !missing, "none"};
}

UnitFailure spawn_failure(const std::exception& error) {
    if (dynamic_cast<const process::PortGuardError*>(&error) != nullptr) return {"port-in-use", false, "none"};
    if (dynamic_cast<const process::LaunchCredentialError*>(&error) != nullptr) return {"launch-credential", true, "none"};
    // The process may be there although its identity could not be confirmed.
    return {"spawn-failed", false, dynamic_cast<const process::SpawnError*>(&error) != nullptr ? "unknown" : "none"};
}

/** Docker and adb do the action in one go: one unit, `spawn` or `stop-process`. */
ControlResult in_one_unit(const std::string& action, UnitLog* units, const std::function<ControlResult()>& work) {
    const char* name = action == "stop" ? "stop-process" : "spawn";
    started(units, name);
    const ControlResult result = work();
    if (!result.ok) failed(units, name, action == "stop" ? UnitFailure{"stop-failed", true, "unknown"} : UnitFailure{"spawn-failed", false, "unknown"});
    else if (action == "stop") succeeded(units, name, Json{{"stopped", true}}, "committed");
    else succeeded(units, name, Json{{"pid", nullptr}, {"version", nullptr}}, "committed");
    return result;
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
    if (code==local_redis::code &&
        (request.actor.starts_with("cc:") ||
         (request.action!="start" && request.action!="restart" && request.action!="stop")))
        return failed_response(request.operation_id,"OPERATION_FAILED","local lifecycle only");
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

    ControlResult result = run_action(service, request.action, request.built(), nullptr);
    if (runtime == "native" && request.action != "stop" && result.ok &&
        result.command != "(noop)" && deps_.wait && deps_.registry) {
        // Check only explicit network probes on the synchronous local control path.
        const auto original = deps_.registry->managed_pid(code);
        try {
            const auto health = service.value("health", Json::object());
            const auto type = string_field(health, "type");
            const bool configured = (type == "http" || type == "tcp") && deps_.probe;
            const auto grace = configured ? std::clamp(health.value("grace_period_sec", 10), 0, 120) : 0;
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(grace);
            for (int attempt = 0; ; ++attempt) {
                if (!deps_.wait(std::chrono::milliseconds(attempt ? 1000 : 300))) {
                    result = startup_failure("interrupted");
                    break;
                }
                const auto probe = configured ? deps_.probe(service) : std::nullopt;
                if (!original || !deps_.registry->validate(code) || deps_.registry->managed_pid(code) != original) {
                    result = startup_failure("early-exit");
                    break;
                }
                if (!configured || (probe && probe->ok)) break;
                if (attempt >= grace || std::chrono::steady_clock::now() >= deadline) {
                    result = startup_failure("health-unconfirmed");
                    break;
                }
            }
        } catch (...) { result = startup_failure("health-unconfirmed"); }
    }
    audit(code, request.action, request.actor, result);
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
    if (code==local_redis::code)
        payload["health"]=!managed ? "stopped" :
            (pid && local_redis::healthy(service,*pid) ? "ready" : "unavailable");
    return completed_response(request.operation_id, payload);
}

ControlResult ServiceExecutor::control(const Json& service, const std::string& action, const std::string& actor, bool built) {
    const ControlResult result = run_action(service, action, built, nullptr);
    audit(string_field(service, "code"), action, actor, result);
    return result;
}

ControlResult ServiceExecutor::run_action(const Json& service, const std::string& action, bool built, UnitLog* units, const Request* grant) {
    const std::string runtime = string_field(service, "runtime");
    if (process::is_local_process_runtime(runtime)) return control_process(service, action, built, units, grant);
    if (runtime == "docker-compose") return control_compose(service, action, units);
    if (runtime == "android") {
        return in_one_unit(action, units, [&] { return control_android(service, action, deps_.android); });
    }
    ControlResult result;
    result.stderr_text = "runtime=" + runtime + " control is not implemented in v0.1";
    result.command = "(not implemented)";
    return in_one_unit(action, units, [&] { return result; });
}

ControlResult ServiceExecutor::control_process(const Json& service, const std::string& action, bool built, UnitLog* units, const Request* grant) {
    const std::string code = string_field(service, "code");
    if (action == "stop") return stop(code, units);
    if (deps_.manager == nullptr || !deps_.inject_env || !deps_.build) {
        ControlResult result;
        result.stderr_text = not_implemented(action);
        result.command = action == "start" ? "spawn " + code : "restart " + code;
        return result;
    }
    const bool native=string_field(service,"runtime")=="native";
    try {
        auto result=action == "start" ? start(service,built,units,grant) : restart(service,built,units,grant);
        if (native && !result.ok && startup::stage(result.command).empty()) return startup_failure("interrupted");
        return result;
    } catch (const std::exception& error) {
        if (!native) throw;
        return process_failure(error);
    }
}

ControlResult ServiceExecutor::control_compose(const Json& service, const std::string& action, UnitLog* units) {
    process::EnvList env;
    if (action == "start" || action == "restart") {
        started(units, "prepare-env");
        try {
            if (!deps_.inject_env) throw std::runtime_error(not_implemented("resolveInjectEnv"));
            env = deps_.inject_env(service);
            const std::string version = deps_.version ? deps_.version(service) : process::service_runtime_version(service);
            process::set_env(env, "EXCUBITOR_SERVICE_VERSION", version);
            process::set_env(env, "VITE_EXCUBITOR_SERVICE_VERSION", version);
            const auto infisical = deps_.infisical ? deps_.infisical(service) : std::nullopt;
            process::assert_startup_env(service, infisical, [&env](const std::string& name) { return process::lookup_env(env, name); });
            succeeded(units, "prepare-env", Json{{"env", env.size()}});
        } catch (const std::exception& error) {
            failed(units, "prepare-env", env_failure(error));
            ControlResult result;
            result.stderr_text = error.what();
            result.command = "resolveStartupEnv";
            return result;
        }
    }
    return in_one_unit(action, units, [&] { return control_docker_compose(service, action, env, deps_.compose); });
}

ControlResult ServiceExecutor::stop(const std::string& code, UnitLog* units) {
    started(units, "stop-process");
    ControlResult result;
    result.command = "kill " + code;
    try {
        const bool ok = deps_.manager != nullptr ? deps_.manager->kill_service(code)
                                                 : process::kill_service(*deps_.registry, code, deps_.stop);
        result.ok = ok;
        result.stdout_text = ok ? "stopped" : "not running";
        result.stderr_text = ok ? "" : "service " + code + " is not managed";
        result.exit_code = ok ? 0 : -1;
        succeeded(units, "stop-process", Json{{"stopped", ok}}, ok ? "committed" : "none");
    } catch (const std::exception& error) {
        result.stderr_text = error.what();
        failed(units, "stop-process", {"stop-failed", true, "unknown"});
    }
    return result;
}

std::optional<ControlResult> ServiceExecutor::prepare_env(const Json& service, process::EnvList& env, UnitLog* units, const Request* grant) {
    started(units, "prepare-env");
    try {
        if (string_field(service,"code")==local_redis::code) {
            local_redis::check_start(service,false);
            return std::nullopt;
        }
        env = grant ? deps_.runtime_env(service,*grant) : deps_.inject_env(service);
        const auto infisical = deps_.infisical ? deps_.infisical(service) : std::nullopt;
        process::assert_startup_env(service, infisical, [&env](const std::string& name) { return process::lookup_env(env, name); });
        succeeded(units, "prepare-env", Json{{"env", env.size()}});
        return std::nullopt;
    } catch (const std::exception& error) {
        failed(units, "prepare-env", env_failure(error));
        if (string_field(service,"runtime")=="native") return environment_failure(string_field(service,"code"),error);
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

process::ServiceBuildResult ServiceExecutor::build(const Json& service, const std::string& reason, bool built, UnitLog* units) {
    if (built) return built_already();
    started(units, "build");
    auto out = deps_.build(service, reason);
    if (string_field(service,"runtime")=="native") {
        out.result.stdout_text.clear();
        out.result.stderr_text=out.result.ok ? "" : "build";
        out.command="startup/build";
    }
    if (units == nullptr) return out;
    const auto directory = process::version_directory(service);
    const auto hash = directory ? process::read_head_hash(*directory) : std::nullopt;
    const std::string& text = out.result.stderr_text.empty() ? out.result.stdout_text : out.result.stderr_text;
    if (out.result.ok) {
        succeeded(units, "build", Json{{"exit_code", fields::or_null(out.result.code)}, {"output_tail", js_tail(text, kUnitTailChars)}, {"git_hash", fields::or_null(hash)}}, "committed");
    } else {
        failed(units, "build", {out.result.timed_out ? "build-timeout" : "build-failed", false, "partial"});
    }
    return out;
}

ControlResult ServiceExecutor::spawn(const Json& service, const process::EnvList& env, std::uint64_t generation, const std::string& said, const std::string& command, UnitLog* units, const Request* grant) {
    const std::string code = string_field(service, "code");
    started(units, "spawn");
    process::SpawnOptions options;
    options.env = env;
    if (grant) options.revalidate = [this,&service,grant] { deps_.revalidate(service,*grant,true); };
    options.expected_generation = generation;
    try {
        const process::SpawnedProcess spawned = deps_.manager->spawn_service(service, options);
        if (units != nullptr) succeeded(units, "spawn", Json{{"pid", spawned.pid}, {"version", process::service_runtime_version(service)}}, "committed");
        return {true, said + std::to_string(spawned.pid), "", 0, command};
    } catch (const std::exception& error) {
        deps_.registry->mark_stopped(code);
        failed(units, "spawn", spawn_failure(error));
        if (string_field(service,"runtime")=="native") return process_failure(error);
        return {false, "", error.what(), -1, command};
    }
}

ControlResult ServiceExecutor::start(const Json& service, bool built, UnitLog* units, const Request* grant) {
    const std::string code = string_field(service, "code");
    const std::string command = "spawn " + string_field(service, "runtime") + ":" + code;
    process::ProcessRegistry& registry = *deps_.registry;
    registry.wait_for_pending_spawn(code);
    if (registry.validate(code)) return {true, "already running", "", 0, "(noop)"};
    const std::uint64_t generation = registry.set_desired(code, process::ProcessRegistry::DesiredState::running);
    process::EnvList env;
    if (auto failure = prepare_env(service, env, units, grant)) {
        registry.mark_stopped(code);
        return *failure;
    }
    const process::ServiceBuildResult made = build(service, "manual-start", built, units);
    if (!made.result.ok) {
        registry.mark_stopped(code);
        return build_failure(made);
    }
    ControlResult result = spawn(service, env, generation, std::string(made.skipped ? "" : "build ok\n") + "spawned pid=", command, units, grant);
    if (!result.ok && result.stderr_text.empty()) result.stderr_text = "start failed";
    return result;
}

ControlResult ServiceExecutor::restart(const Json& service, bool built, UnitLog* units, const Request* grant) {
    const std::string code = string_field(service, "code");
    const std::string command = "restart " + code;
    process::ProcessRegistry& registry = *deps_.registry;
    const std::uint64_t emergencies_before = emergencies(code);
    registry.cancel_restart(code);
    registry.wait_for_pending_spawn(code);
    process::EnvList env;
    if (auto failure = prepare_env(service, env, units, grant)) return *failure;
    const process::ServiceBuildResult made = build(service, "manual-restart", built, units);
    if (!made.result.ok) return build_failure(made);
    const ControlResult overtaken{false, "", "service " + code + " was stopped by an emergency action during the restart", -1, command};
    if (emergencies(code) != emergencies_before) return overtaken;
    if (grant) deps_.revalidate(service,*grant,false);
    started(units, "stop-process");
    if (registry.validate(code)) {
        try {
            if (!deps_.manager->kill_service(code)) return {false, "", "service " + code + " stopped before restart", -1, command};
        } catch (const std::exception& error) {
            failed(units, "stop-process", {"stop-failed", true, "unknown"});
            return {false, "", error.what(), -1, command};
        }
        succeeded(units, "stop-process", Json{{"stopped", true}}, "committed");
    } else {
        succeeded(units, "stop-process", Json{{"stopped", false}});
    }
    const std::uint64_t generation = registry.set_desired(code, process::ProcessRegistry::DesiredState::running);
    // An emergency from here on makes the generation an old one, and the start refuses it.
    if (emergencies(code) != emergencies_before) {
        registry.mark_stopped(code);
        return overtaken;
    }
    ControlResult result = spawn(service, env, generation, std::string(made.skipped ? "" : "build ok\n") + "restarted pid=", command, units, grant);
    if (!result.ok && result.stderr_text.empty()) result.stderr_text = "restart failed";
    return result;
}

std::optional<bool> ServiceExecutor::is_running(const Json& service) const {
    const std::string runtime = string_field(service, "runtime");
    if (process::is_local_process_runtime(runtime)) return deps_.registry->validate(string_field(service, "code"));
    if (runtime != "android") return std::nullopt;
    try {
        return fields::boolean(android_status(service, deps_.android), "running");
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::string ServiceExecutor::check_health(const Json& service, UnitLog& units) {
    units.start("health-check");
    const bool local = process::is_local_process_runtime(string_field(service, "runtime"));
    const long long deadline = deps_.now_ms() + kHealthDeadline.count();
    bool asked = false;
    int checks = 0;
    int passed = 0;
    while (passed < kHealthPasses) {
        if (!deps_.wait(kHealthInterval)) {
            units.fail("health-check", {"interrupted", true, "committed"});
            return "failed";
        }
        const auto running = is_running(service);
        if (local && running == false) {
            units.fail("health-check", {"exited", false, "committed"});
            return "failed";
        }
        ++checks;
        const auto answer = deps_.probe(service);
        asked = answer.has_value();
        // Docker without a health check says nothing: its own command succeeded, and that is all there is.
        passed = (answer ? answer->ok : running.value_or(true)) ? passed + 1 : 0;
        if (passed < kHealthPasses && deps_.now_ms() >= deadline) {
            units.fail("health-check", {"unhealthy", false, "committed"});
            return "failed";
        }
    }
    const std::string health = asked ? "ok" : "alive";
    units.succeed("health-check", Json{{"health", health}, {"checks", checks}, {"checked_at", deps_.now_ms()}});
    return health;
}

Json ServiceExecutor::operate(const Request& request, UnitLog& units) {
    units.plan({"check"});
    units.start("check");
    const Json catalog = deps_.catalog();
    const Json* found = find_service(catalog, request.code);
    const bool stopping = request.action == "stop";
    Json value = Json{{"code", request.code}, {"action", request.action}, {"changed", false}, {"running", nullptr}, {"pid", nullptr}, {"git_hash", nullptr}, {"health", nullptr}};
    const auto answer = [&](const std::string& error, const std::string& message) {
        value["units"] = units.json();
        const Json payload{{"kind", "service-operation"}, {"value", value}};
        return error.empty() ? completed_response(request.operation_id, payload) : failed_response(request.operation_id, error, message, payload);
    };
    if (request.code == local_redis::code) {
        units.fail("check", {"catalog-changed", false, "none"});
        return answer("OPERATION_FAILED", "local lifecycle only");
    }
    if (found == nullptr || (is_disabled(*found) && !stopping)) {
        // It was there when the request was taken.
        units.fail("check", {"catalog-changed", true, "none"});
        return answer(found == nullptr ? "SERVICE_NOT_FOUND" : "SERVICE_DISABLED", "service " + request.code + (found == nullptr ? " is not in the catalog" : " is disabled"));
    }
    const Json& service = *found;
    const bool local = process::is_local_process_runtime(string_field(service, "runtime"));
    if (!request.runtime.is_null() && (string_field(service,"runtime")!="native" || !deps_.runtime_env || !deps_.revalidate)) {
        units.fail("check", {"runtime-denied", false, "none"});
        return answer("OPERATION_FAILED","runtime injection denied");
    }
    if (local) deps_.registry->wait_for_pending_spawn(request.code);
    const auto running = is_running(service);
    if (!request.runtime.is_null() && request.action=="start" && running==true) {
        // Only a replay can report a previous success. Never claim a new grant
        // reached an existing process.
        units.fail("check", {"runtime-denied", false, "none"});
        return answer("OPERATION_FAILED","runtime injection denied");
    }
    const auto directory = process::version_directory(service);
    const auto hash = directory ? process::read_head_hash(*directory) : std::nullopt;
    const bool noop = stopping ? running == false : request.action == "start" && running == true;
    // Docker and adb build nothing, and replace what runs in one command.
    const bool will_build = local && !stopping && !noop && !request.built() && !string_field(service, "build_command").empty();
    std::vector<std::string> plan;
    if (stopping) {
        if (!noop) plan.push_back("stop-process");
    } else {
        if (!noop) {
            if (string_field(service, "runtime") != "android") plan.push_back("prepare-env");
            if (will_build) plan.push_back("build");
            if (local && request.action == "restart" && running == true) plan.push_back("stop-process");
            plan.push_back("spawn");
        }
        plan.push_back("health-check");
    }
    units.succeed("check", Json{{"code", request.code}, {"running", fields::or_null(running)}, {"git_hash", fields::or_null(hash)}, {"will_build", will_build}});
    units.plan(plan);

    ControlResult result{true, "", "", 0, "(noop)"};
    if (noop && stopping && local) {
        // Not running, but an automatic restart may be waiting for its time.
        (void)stop(request.code, nullptr);
    }
    if (!noop) {
        try {
            result = run_action(service, request.action, !will_build, &units, request.runtime.is_null() ? nullptr : &request);
        } catch (const std::exception& error) {
            result = {false, "", error.what(), -1, request.action + " " + request.code};
        }

        // What ended the work without a unit of its own to say so, like an emergency in the middle of a restart.
        if (!result.ok) fail_open_unit(units);
    }
    value["changed"] = !noop && result.ok;
    if (result.ok && !stopping) value["health"] = check_health(service, units);
    if (string_field(service,"runtime")=="native" && !stopping) {
        if (value["health"]=="failed") {
            result=startup_failure(is_running(service)==false ? "early-exit" : "health-unconfirmed");
        }
        const auto stage=startup::stage(result.command);
        if (!stage.empty()) value["startup_stage"]=stage;
    }
    if (!noop) audit(request.code,request.action,request.actor,result);
    const auto now_running = is_running(service);
    value["running"] = now_running ? Json(*now_running) : stopping && result.ok ? Json(false) : value["health"].is_string() && value["health"] != "failed" ? Json(true) : Json(nullptr);
    const auto pid = local ? deps_.registry->managed_pid(request.code) : std::nullopt;
    value["pid"] = fields::or_null(pid);
    value["git_hash"] = fields::or_null(directory ? process::read_head_hash(*directory) : std::nullopt);
    if (!result.ok && value["health"]!="failed") return answer("CONTROL_FAILED", result.stderr_text.empty() ? "service " + request.code + " " + request.action + " failed" : result.stderr_text);
    if (value["health"] == "failed") return answer("UNHEALTHY", "service " + request.code + " did not pass its health check");
    return answer("", "");
}

void ServiceExecutor::audit(const std::string& code, const std::string& action, const std::string& actor,
                            const ControlResult& result) {
    if (deps_.database == nullptr) return;
    Json payload = Json::object();
    payload["ok"] = result.ok;
    payload["exit_code"] = result.exit_code;
    payload["command"] = result.command;
    const auto stage=startup::stage(result.command);
    if (!stage.empty()) payload["startup_stage"]=stage;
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
