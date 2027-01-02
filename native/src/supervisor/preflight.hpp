// Domain: launch
// runPreflight (src/launch/preflight.ts): whether a service has what it needs before it is started (its
// folder, script, executable or compose file, its environment), and which of its ports are taken. Only a
// failing check makes it not ready; an occupied port is a warning.
#pragma once

#include "process/listeners.hpp"
#include "process/service_spawn.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::supervisor {

using lapilli::Json;

struct PreflightDeps {
    std::function<bool(const std::string& path)> exists;
    /** resolveInjectEnv; throws when the service must not start. */
    std::function<process::EnvList(const Json& service)> inject_env;
    /** resolveServiceInfisical for the required env. */
    std::function<std::optional<Json>(const Json& service)> infisical;
    /** runtime native: why the executable cannot start directly (default process::native_exec_problem). */
    std::function<std::optional<std::string>(const std::string& path)> native_exec;
};

struct PreflightCheck {
    std::string kind;
    /** ok, warn or fail */
    std::string status;
    std::string detail;
};

struct ServicePreflight {
    std::string code;
    std::string name;
    bool ready = false;
    std::size_t injected_keys = 0;
    std::vector<PreflightCheck> checks;
};

/** One service, without its ports. */
ServicePreflight preflight_service(const Json& service, const PreflightDeps& deps);
/** checkPorts: free or taken, for each port the service declares. */
std::vector<PreflightCheck> preflight_ports(const Json& service, const std::vector<process::PortListener>& listeners);

/** `ready` for one service: nullopt when ready, else the first failing check's detail. */
std::optional<std::string> preflight_failure(const Json& service, const PreflightDeps& deps);

/** runPreflight: the catalog services in `codes`, in catalog order. */
std::vector<ServicePreflight> run_preflight(const Json& services, const std::vector<std::string>& codes, const PreflightDeps& deps,
                                            const std::vector<process::PortListener>& listeners);
/** The PreflightReport document. */
Json preflight_report_json(const std::vector<ServicePreflight>& report);

} // namespace excubitor::supervisor
