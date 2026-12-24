// Domain: local-control
// LocalControlSupervisor.executeService (supervisor.ts) and controlService (control/manager.ts)
// for the Dispatcher's Host. For the services Excubitor spawns itself (node / python /
// dev-process-md / app): status, stop and kill-port (3c-1), start and restart (3c-2c, with the
// environment, the build and the ProcessManager). 3c-3: claude-port-fix, the docker-compose runtime
// (the environment and the version go to the docker CLI) and the Android runtime (adb).
#pragma once

#include "db/sqlite.hpp"
#include "process/build.hpp"
#include "process/lifecycle.hpp"
#include "process/registry.hpp"
#include "process/stop.hpp"
#include "supervisor/android_control.hpp"
#include "supervisor/compose_control.hpp"
#include "supervisor/control_result.hpp"
#include "supervisor/emergency.hpp"
#include "supervisor/request.hpp"

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::supervisor {


/** boundControlResult, as the `value` of a control-result payload. */
Json bound_control_result(const ControlResult& result);

struct ServiceExecutorDeps {
    /** SupervisorCatalogRuntime.refresh(): the current catalog (CatalogSchema output). */
    std::function<Json()> catalog;
    process::ProcessRegistry* registry = nullptr;
    /** The audit_log table; null leaves the audit out (tests). */
    db::Database* database = nullptr;
    process::StopDeps stop;
    KillPortDeps kill_port;
    /** Starts and stops (3c-2c); without it start / restart are refused and stop uses `stop`. */
    process::ProcessManager* manager = nullptr;
    /** resolveInjectEnv: the service's environment. Throws with Node's message. */
    std::function<process::EnvList(const Json& service)> inject_env;
    /** resolveServiceInfisical for the startup env check. */
    std::function<std::optional<Json>(const Json& service)> infisical;
    /** runServiceBuild. */
    std::function<process::ServiceBuildResult(const Json& service, const std::string& reason)> build;
    /** resolveServiceRuntimeVersion for docker compose (process::service_runtime_version when empty). */
    std::function<std::string(const Json& service)> version;
    ComposeDeps compose;
    AndroidDeps android;
    ClaudeCliDeps claude;
    std::function<void(const std::string&)> log_error = [](const std::string&) {};
};

/** Thread-safety: thread-safe as long as the dispatcher runs one start, stop or restart of a service at a time; an emergency may run beside it.
    Reentrancy: ServiceExecutorDeps must not call execute() or control(). */
class ServiceExecutor {
public:
    explicit ServiceExecutor(ServiceExecutorDeps deps);

    /** The whole response for a service request (Host::execute_service). */
    Json execute(const Request& request);

    /** controlService: the action on a catalog service, audited under `actor` (also the reaper's recovery start).
        `built`: the caller has just run build_command; a start or restart does not run it again. */
    ControlResult control(const Json& service, const std::string& action, const std::string& actor, bool built = false);

private:
    Json status(const Request& request, const Json& service);
    ControlResult control_process(const Json& service, const std::string& action, bool built);
    ControlResult control_compose(const Json& service, const std::string& action);
    ControlResult start(const Json& service, bool built);
    ControlResult restart(const Json& service, bool built);
    ControlResult stop(const std::string& code);
    /** The environment and its check; an error result when the service must not start. */
    std::optional<ControlResult> prepare_env(const Json& service, process::EnvList& env);
    void audit(const std::string& code, const std::string& action, const std::string& actor, const ControlResult& result);

    /** Counts an emergency on the service, before its processes are touched. */
    void begin_emergency(const std::string& code);
    [[nodiscard]] std::uint64_t emergencies(const std::string& code) const;

    ServiceExecutorDeps deps_;
    mutable std::mutex mutex_;
    std::map<std::string, std::uint64_t> emergencies_;
};

} // namespace excubitor::supervisor
