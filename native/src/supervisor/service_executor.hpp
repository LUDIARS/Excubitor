// LocalControlSupervisor.executeService (supervisor.ts) and controlService (control/manager.ts)
// for the Dispatcher's Host. 3c-1 runs status, stop and kill-port for the services Excubitor
// spawns itself (node / python / dev-process-md / app); start, restart, claude-port-fix and the
// docker-compose / Android runtimes answer CONTROL_FAILED / EMERGENCY_FAILED / OPERATION_FAILED
// with "not implemented in the native supervisor yet" until 3c-2 and 3c-3.
#pragma once

#include "db/sqlite.hpp"
#include "process/registry.hpp"
#include "process/stop.hpp"
#include "supervisor/emergency.hpp"
#include "supervisor/request.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::supervisor {

/** ControlResult before bounding (boundControlResult). */
struct ControlResult {
    bool ok = false;
    std::string stdout_text;
    std::string stderr_text;
    long long exit_code = -1;
    std::string command;
};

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
    std::function<void(const std::string&)> log_error = [](const std::string&) {};
};

class ServiceExecutor {
public:
    explicit ServiceExecutor(ServiceExecutorDeps deps);

    /** The whole response for a service request (Host::execute_service). */
    Json execute(const Request& request);

private:
    Json status(const Request& request, const Json& service);
    ControlResult control(const Json& service, const std::string& action, const std::string& actor);
    ControlResult control_process(const std::string& code, const std::string& action);
    void audit(const std::string& code, const std::string& action, const std::string& actor, const ControlResult& result);

    ServiceExecutorDeps deps_;
};

} // namespace excubitor::supervisor
