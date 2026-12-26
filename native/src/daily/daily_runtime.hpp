// Domain: update
// createDailyRuntime (src/update/daily/runtime.ts) and the health probe it uses
// (probeServiceHealth in src/scanner/health.ts):
//   running: the Excubitor backend's state; a process Excubitor manages (validated); the
//            containers of a docker-compose service (all running or none, else an error).
//   stop / start: the backend, or controlService as "daily-update" (compose restarts on start).
//   healthy: running, then the service's health check (http: a 2xx within 1 s; tcp: 127.0.0.1
//            accepts; cmd: exits 0; process: the image is running; otherwise a declared port is
//            listening). The backend and plain processes count as healthy once running.
#pragma once
#include "daily/daily_command.hpp"
#include "daily/daily_transaction.hpp"
#include "supervisor/control_result.hpp"
#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>
#include <chrono>
#include <functional>
#include <string>

namespace excubitor::daily {

using lapilli::Json;

struct HealthProbeDeps {
    /** The HTTP exchange (lapilli::http::fetch in the supervisor). */
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
    std::function<bool(int port, std::chrono::milliseconds timeout)> tcp_connect;
    /** health.command with health.args (no shell), true when it exits 0 in time. */
    std::function<bool(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                       std::chrono::milliseconds timeout)>
        run;
    /** The image names running on this host (nullopt when they cannot be listed). */
    std::function<std::optional<std::vector<std::string>>()> images;
    /** The ports listening (outside Tailscale's serve addresses when the service uses it). */
    std::function<std::vector<int>(const Json& service)> listening_ports;
};

/** probeServiceHealth(svc).ok with a 1 s timeout. */
bool probe_service_health(const Json& service, const HealthProbeDeps& deps, std::chrono::milliseconds timeout = std::chrono::milliseconds(1000));

/** The real probes (fetch must be supplied by the caller that links Lapilli::net). */
HealthProbeDeps default_health_probe_deps(std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch);

struct DailyRuntimeHooks {
    std::function<Json()> catalog;
    std::function<bool()> backend_running;
    std::function<void()> backend_start;
    std::function<void()> backend_stop;
    /** validateManagedProcess(code). */
    std::function<bool(const std::string& code)> validate_managed;
    /** controlService(svc, action, actor). */
    std::function<supervisor::ControlResult(const Json& service, const std::string& action, const std::string& actor)> control;
    DailyCommand command = daily_command;
    HealthProbeDeps health;
    /** process.cwd() (a compose service without cwd runs docker here). */
    std::string process_cwd;
};

DailyRuntime make_daily_runtime(DailyRuntimeHooks hooks);

} // namespace excubitor::daily
