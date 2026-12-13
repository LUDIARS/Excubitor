// ops/emergency.ts: the emergency actions on a service's port. 3c-1 has kill-port (end whatever
// listens on one of the service's declared ports; tailscaled forwarding a tailscale_serve
// service is left alone). claude-port-fix comes in 3c-3.
#pragma once

#include "process/listeners.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::supervisor {

using lapilli::Json;

/** EmergencyResult before bounding (boundEmergencyResult). */
struct EmergencyResult {
    bool ok = false;
    std::string action;
    std::string code;
    std::optional<long long> port;
    std::vector<long long> pids;
    std::string stdout_text;
    std::string stderr_text;
    std::optional<std::string> prompt;
};

/** One kill command's outcome (execCapture). */
struct KillOutcome {
    bool ok = false;
    std::string stdout_text;
    std::string stderr_text;
    std::optional<int> exit_code;
};

struct KillPortDeps {
    std::function<std::vector<process::PortListener>()> listeners;
    /** Windows: taskkill /PID <pid> /T /F; POSIX: kill -TERM <pid> (15 s). */
    std::function<KillOutcome(long long pid)> kill;
};

KillPortDeps default_kill_port_deps();

/** killServicePort. */
EmergencyResult kill_service_port(const Json& service, std::optional<long long> port_override, const KillPortDeps& deps);

/** boundEmergencyResult, as the `value` of an emergency-result payload. */
Json bound_emergency_result(const EmergencyResult& result);

} // namespace excubitor::supervisor
