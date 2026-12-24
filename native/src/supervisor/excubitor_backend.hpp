// Domain: local-control
// ExcubitorBackendController (local-control/excubitor-backend.ts): the supervisor's ownership of
// the Excubitor backend (`node dist/server.js --service`).
//   - start: a fresh instance token is persisted before the spawn, the pid right after it, then
//     /health must answer with that pid and token (the readiness timeout, extended once while the
//     process lives); restarts back off 1 s .. 30 s.
//   - adoption: after a supervisor restart the persisted pid and token are adopted only when
//     /health still answers with both; a live process that cannot be verified is never replaced.
//   - monitors: an owned backend whose health identity fails 3 checks in a row is terminated and
//     restarted; an adopted one is watched every second.
//   - preserve: a supervisor shutdown leaves the backend running and only drops its monitors.
// Every effect (spawn, signals, health, persistence) is injectable; operations are serialised like
// Node's lifecycle queue, and the exit watcher, monitors and restart timer run on their own threads.
#pragma once

#include <lapilli/json.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::supervisor {

using lapilli::Json;

constexpr long long kDefaultBackendReadinessTimeoutMs = 90000;
constexpr long long kMinBackendReadinessTimeoutMs = 10000;
constexpr long long kMaxBackendReadinessTimeoutMs = 600000;
constexpr const char* kBackendReadinessTimeoutEnv = "EXCUBITOR_BACKEND_READINESS_TIMEOUT_MS";

enum class ReadinessDecision { wait, extend, exited, timeout };

/** readinessDecision: wait; extend once at the timeout while the process lives; then give up. */
ReadinessDecision readiness_decision(long long elapsed_ms, long long timeout_ms, bool process_alive, bool extended);

struct ReadinessTimeoutResolution {
    long long value = kDefaultBackendReadinessTimeoutMs;
    /** "env" | "config" | "default". */
    std::string source = "default";
    /** "<source>: <detail>" for each value that was ignored. */
    std::vector<std::string> ignored;
};

/** resolveBackendReadinessTimeout: env first, then the config store, then 90 s (10 s .. 600 s). */
ReadinessTimeoutResolution resolve_backend_readiness_timeout(const std::optional<std::string>& env, const Json& configured);

struct BackendExit {
    std::optional<long long> code;
    std::optional<std::string> signal;
};

/** The readiness milestones the supervisor logs. */
struct BackendReadinessEvent {
    /** "extended" | "ready". */
    std::string kind;
    std::optional<long long> pid;
    long long timeout_ms = 0;
    std::string last_error;
    long long startup_ms = 0;
};

/** One GET /health: the JSON body of an ok response, else why there was none (fetch's message). */
struct HealthProbe {
    std::optional<Json> body;
    std::string error;
};

struct BackendDeps {
    /** Spawns the backend with EXCUBITOR_INSTANCE_TOKEN; returns its pid. Throws when it cannot start. */
    std::function<long long(const std::string& instance_token)> spawn;
    /** Blocks until the spawned pid exits. */
    std::function<BackendExit(long long pid)> wait_exit;
    /** child.kill(SIGTERM / SIGKILL); false when it could not be signalled. */
    std::function<bool(long long pid, bool force)> signal;
    std::function<bool(long long pid)> is_alive;
    /** GET /health (1 s). */
    std::function<HealthProbe()> probe_health;
    /** Before a spawn, refuse when something else already answers /health (the real spawn only). */
    bool spawn_checks_occupant = false;
    /** Waits for the spawned backend to become ready (the /health poll by default). Throws. */
    std::function<void(long long pid)> wait_until_ready;
    /** terminatePid for an adopted backend. Throws. */
    std::function<void(long long pid)> terminate_adopted;
    /** Durable status (the state file). Throws when the write fails. */
    std::function<void(const Json& status)> on_status;
    std::function<void(const std::string& message)> on_error;
    std::function<void(const BackendReadinessEvent& event)> on_readiness;
    std::function<long long()> readiness_timeout_ms;
    std::function<std::string()> new_token;

    std::chrono::milliseconds readiness_poll{100};
    std::chrono::milliseconds restart_base_delay{1000};
    std::chrono::milliseconds restart_max_delay{30000};
    std::chrono::milliseconds stop_timeout{10000};
    std::chrono::milliseconds force_stop_timeout{2000};
    std::chrono::milliseconds adopted_monitor_interval{1000};
    int adopted_identity_failure_threshold = 3;
    std::chrono::milliseconds health_monitor_interval{5000};
    int health_failure_threshold = 3;
};

struct BackendLaunchConfig {
    /** The Excubitor checkout (cwd, and dist/server.js under it). */
    std::string root_dir;
    /** process.execPath: the Node that runs the backend. */
    std::string node_path;
    /** data/process-logs/excubitor-backend.{out,err}.log. */
    std::string stdout_path;
    std::string stderr_path;
    /** EXCUBITOR_PORT (17332 by default). */
    int port = 17332;
    /**
     * Stage 4b: excubitor-backend.exe, started as `<exe> --service --node=<node_path>` in place of
     * `node dist/server.js --service` (empty = the Node backend directly).
     */
    std::string native_backend_path;
};

/**
 * The backend the supervisor starts. EXCUBITOR_BACKEND_RUNTIME: `node` = dist/server.js directly,
 * `native` = excubitor-backend(.exe) next to the supervisor executable (it must exist), unset or
 * blank = native when that file exists, else node. Returns the exe path, or "" for node. Throws
 * std::invalid_argument for another value, or for `native` without the file.
 */
std::string select_native_backend(const std::optional<std::string>& runtime, const std::string& supervisor_executable,
                                  const std::function<bool(const std::string&)>& is_file);

/**
 * The real effects: the backend spawned outside the supervisor's job (Windows) / in its own
 * session (POSIX) with the logs appended, /health over loopback, taskkill / SIGTERM.
 */
BackendDeps default_backend_deps(const BackendLaunchConfig& config);

class ExcubitorBackendController {
public:
    explicit ExcubitorBackendController(BackendDeps deps);
    ~ExcubitorBackendController();
    ExcubitorBackendController(const ExcubitorBackendController&) = delete;
    ExcubitorBackendController& operator=(const ExcubitorBackendController&) = delete;

    /** The excubitor-status payload. */
    Json status() const;
    /** Adopts the persisted backend when its health identity still matches. */
    bool adopt(const std::optional<Json>& previous);
    /** Recovers an orphaned backend or starts a replacement (stopped stays stopped). Throws. */
    Json recover(const std::optional<Json>& previous);
    Json start();
    Json stop();
    Json restart();
    /** Drops the monitors and the restart timer; the backend keeps running. */
    void preserve_for_supervisor_shutdown();

private:
    struct Shared;
    std::shared_ptr<Shared> shared_;
};

} // namespace excubitor::supervisor
