// Domain: scanner
// One health check of every service (src/scanner/health.ts, health-body.ts, host-process.ts,
// native-ownership.ts): HTTP, TCP, a command, a process name, or the declared port. The OS is read once
// per round for all services, and probes run a few at a time.
#pragma once

#include "monitor/process_snapshot.hpp"
#include "process/listeners.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::monitor {

struct ServiceHealth {
    bool ok = false;
    /** http, tcp, cmd, process, port, not_configured or failed */
    std::string reason = "not_configured";
    std::optional<std::string> detail;
    /** The `version` the service names in its health body (http only). */
    std::optional<std::string> reported_version;
};

/** What a round shares between its probes; a kind no service needs is not read. */
struct HealthObservations {
    std::optional<std::set<long long>> listening;
    /** Without the listeners on Tailscale addresses (for `tailscale_serve: true`). */
    std::optional<std::set<long long>> listening_outside_tailscale;
    /** Lower-case executable names. */
    std::optional<std::set<std::string>> images;
};

struct ProbeDeps {
    std::function<std::vector<process::RawListener>()> raw_listeners;
    /** The names of the running programs; nullopt when they cannot be listed. */
    std::function<std::optional<std::set<std::string>>()> images;
};

HealthObservations read_health_observations(const lapilli::Json& services, const ProbeDeps& deps);

/** probeServiceHealth */
ServiceHealth probe_service(const lapilli::Json& service, const HealthObservations& observed,
                            std::chrono::milliseconds timeout = std::chrono::milliseconds(1000));

/** serviceHealthResults: by code, at most `concurrency` at once. */
std::map<std::string, ServiceHealth> probe_services(const lapilli::Json& services, const HealthObservations& observed,
                                                    std::size_t concurrency);

/** extractReportedVersion for a body already read (nullopt: not JSON, no usable version). */
std::optional<std::string> reported_version_of(const std::string& body);

/** The names of a process list, lower case; nullopt when no process has one. */
std::optional<std::set<std::string>> images_of(const ProcessSnapshot& snapshot);

/** needsOwnershipCheck: runtime native with a declared port. */
bool needs_ownership_check(const lapilli::Json& service);
/** verifyNativeOwnership: a good answer from a port another pid holds is a failure. */
ServiceHealth verify_native_ownership(const lapilli::Json& service, ServiceHealth result,
                                      const std::vector<process::PortListener>& listeners, std::optional<long long> recorded_pid);

} // namespace excubitor::monitor
