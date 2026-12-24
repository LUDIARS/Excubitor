// Domain: service-startup
// The process side of a service's lifecycle (manager.ts spawnService / onExit / autoRestart /
// killService):
//   start:   reserve under a generation -> free the declared port -> plan the launch (and refuse
//            hot reload) -> the child's environment (the supervisor's own minus its credentials,
//            the injected one, the Cernere launch credential, the runtime version) -> recheck the
//            generation -> the start records -> spawn.
//            Windows: always outside the supervisor's job (WMI + launcher), then the pid is held
//            as an adoption once its creation time is confirmed.
//            POSIX:   a detached child of this supervisor; an exit watcher thread reaps it.
//   exit:    the instance row, then the restart policy (on-failure / always, with backoff
//            1 s, 2 s, 4 s ... 30 s, up to max_restart; then an error task).
//   stop:    cancels pending work, waits for a start in progress, stops the child or the
//            verified adoption.
// The Concordia crash-fix dispatch and the deployment notification are not ported yet (hooks).
#pragma once

#include "process/build.hpp"
#include "process/executable_resolver.hpp"
#include "process/identity.hpp"
#include "process/process_log.hpp"
#include "process/registry.hpp"
#include "process/service_spawn.hpp"
#include "process/stop.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace excubitor::db {
class Database;
}

namespace excubitor::process {

struct SpawnOptions {
    /** The injected environment and overrides (opts.env), over the supervisor's own. */
    EnvList env;
    std::optional<std::string> restart_policy;
    std::optional<long long> max_restart;
    long long initial_restart_count = 0;
    bool allow_hot_reload = false;
    std::optional<std::uint64_t> expected_generation;
};

struct SpawnedProcess {
    std::string code;
    long long pid = 0;
    EpochMs started_at = 0;
    long long restart_count = 0;
    /** A child of this supervisor (POSIX); false for a breakaway adoption. */
    bool child = false;
};

struct ChildExit {
    std::optional<long long> code;
    /** "SIGTERM" ...; nullopt for a normal exit. */
    std::optional<std::string> signal;
};

struct LifecycleDeps {
    ProcessLogConfig log;
    /** updateInstanceStatus(code, state, pid, exit_code, startedAt). */
    std::function<void(const std::string& code, const std::string& state, std::optional<long long> pid,
                       std::optional<long long> exit_code, std::optional<EpochMs> started_at)>
        record;
    /** runtime native: the executable recorded with the pid (service_instances.extra.executable). */
    std::function<void(const std::string& code, const std::optional<std::string>& executable)> record_executable;
    /** The error_tasks row (raiseRestartLimitError / raiseRestartBuildError). */
    std::function<void(const std::string& code, const std::string& summary, const std::optional<std::string>& excerpt)>
        raise_error_task;
    /** clearDeclaredPort for the service, given the pid it already manages. */
    std::function<void(const lapilli::Json& service, std::optional<long long> managed_pid)> clear_port;
    /** process.env. */
    std::function<EnvList()> supervisor_env = current_environment;
    /** prepareSpawnEnv: the Cernere launch credential (identity by default). */
    std::function<EnvList(const lapilli::Json& service, const EnvList& env)> prepare_env;
    /** resolveServiceRuntimeVersion(svc).value. */
    std::function<std::string(const lapilli::Json& service)> version;
    /** resolveExecutable with the child's environment. */
    std::function<ResolvedCommand(const std::string& command, const std::optional<std::string>& cwd, const EnvList& env)> resolve;
    std::function<long long(const SpawnRequest&)> spawn_outside_job;
    std::function<long long(const SpawnRequest&)> spawn_child;
    /** Blocks until the child exits and reaps it. */
    std::function<ChildExit(long long pid)> wait_child;
    std::function<IdentityOutcome(long long pid, EpochMs expected)> wait_identity;
    std::function<bool(long long)> is_alive;
    /** treeKill; throws when the tree survives. */
    std::function<void(long long)> tree_kill;
    std::function<ServiceBuildResult(const lapilli::Json& service, const std::string& reason)> build;
    /** resolveServiceInfisical for the startup env check of an automatic restart. */
    std::function<std::optional<lapilli::Json>(const lapilli::Json& service)> infisical;
    /** notifyDeployment: a service of a checkout came up (not when the catalog says deploy_notify: false). */
    std::function<void(const lapilli::Json& service, const std::string& version, const SpawnedProcess& started)> deployed;
    /** Stopping an adoption (killService's adopted branch). */
    StopDeps stop;
    std::function<EpochMs()> now;
    std::function<void(const std::string&)> info = [](const std::string&) {};
    std::function<void(const std::string&)> error = [](const std::string&) {};
    /** Spawn outside the supervisor's job (always on Windows: spawnsOutsideJob). */
    bool outside_job =
#ifdef _WIN32
        true;
#else
        false;
#endif
    std::chrono::milliseconds termination_grace{5000};
    /** The restart delay for a restart count (1 s * 2^n, at most 30 s). */
    std::function<std::chrono::milliseconds(long long previous_restarts)> restart_delay;
};

/** The OS, the DB, the process logs and the catalog-independent defaults. */
LifecycleDeps default_lifecycle_deps(db::Database& database, ProcessLogConfig log);

/** inheritableSupervisorEnv: without INFISICAL_CLIENT_ID / INFISICAL_CLIENT_SECRET. */
EnvList inheritable_supervisor_env(const EnvList& env);
/** `{ ...base, ...overrides }` (names case-insensitive on Windows, the later name kept). */
EnvList merge_env(const EnvList& base, const EnvList& overrides);
/** Sets (replacing) one variable. */
void set_env(EnvList& env, const std::string& name, const std::string& value);

class ProcessManager {
public:
    ProcessManager(ProcessRegistry& registry, LifecycleDeps deps);
    ~ProcessManager();
    ProcessManager(const ProcessManager&) = delete;
    ProcessManager& operator=(const ProcessManager&) = delete;

    /** spawnService. Throws with Node's messages (the failure is also in the logs and the row). */
    SpawnedProcess spawn_service(const lapilli::Json& service, SpawnOptions options);
    /** killService. Throws StopError. */
    bool kill_service(const std::string& code);

    ProcessRegistry& registry() { return registry_; }

private:
    struct Shared;
    ProcessRegistry& registry_;
    std::shared_ptr<Shared> shared_;
};

} // namespace excubitor::process
