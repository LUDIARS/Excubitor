// Domain: service-startup
#include "common/runtime_env.hpp"
#include "common/local_redis.hpp"
#include "process/lifecycle.hpp"

#include "db/sqlite.hpp"
#include "process/breakaway.hpp"
#include "process/executable_resolver.hpp"
#include "process/instances.hpp"
#include "process/launch_credential.hpp"
#include "process/launch_plan.hpp"
#include "process/native_exec.hpp"
#include "process/listeners.hpp"
#include "process/port_guard.hpp"
#include "process/port_rules.hpp"
#include "process/service_version.hpp"
#include "process/startup_env.hpp"
#include "process/terminate.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <system_error>
#include <thread>

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <sys/wait.h>
#endif

namespace excubitor::process {

using lapilli::Json;

namespace {

constexpr EpochMs kBreakawayStartToleranceMs = 30000;
constexpr std::chrono::milliseconds kBreakawayIdentityWait{10000};
constexpr std::chrono::milliseconds kBreakawayIdentityRetry{100};

#ifdef _WIN32
std::string upper_ascii(std::string text) {
    for (char& c : text) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    }
    return text;
}
#endif

bool same_name(const std::string& a, const std::string& b) {
#ifdef _WIN32
    return upper_ascii(a) == upper_ascii(b);
#else
    return a == b;
#endif
}

std::optional<std::string> string_field(const Json& object, const char* key) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_string()) return std::nullopt;
    return found->get<std::string>();
}

std::optional<long long> integer_field(const Json& object, const char* key) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_number()) return std::nullopt;
    return static_cast<long long>(found->get<double>());
}

std::string code_of(const Json& service) { return string_field(service, "code").value_or(""); }

std::string join_command(const std::string& command, const std::vector<std::string>& args) {
    std::string out = command;
    for (const std::string& arg : args) out += " " + arg;
    return out;
}

/** crypto.randomUUID(). */
std::string random_uuid() {
    std::string hex = lapilli::crypto::random_hex(16);
    hex[12] = '4';
    const char variant[] = "89ab";
    hex[16] = variant[static_cast<unsigned char>(hex[16]) % 4];
    return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" + hex.substr(20);
}

/** output.slice(-2000) in UTF-16 units. */
std::string tail_units(const std::string& text, std::size_t units) {
    const std::u16string wide = lapilli::text::to_utf16(text);
    if (wide.size() <= units) return text;
    return lapilli::text::to_utf8(std::u16string_view(wide).substr(wide.size() - units));
}

#ifndef _WIN32
std::string signal_name(int number) {
    switch (number) {
    case SIGTERM:
        return "SIGTERM";
    case SIGKILL:
        return "SIGKILL";
    case SIGINT:
        return "SIGINT";
    case SIGHUP:
        return "SIGHUP";
    case SIGQUIT:
        return "SIGQUIT";
    case SIGABRT:
        return "SIGABRT";
    case SIGSEGV:
        return "SIGSEGV";
    case SIGBUS:
        return "SIGBUS";
    case SIGPIPE:
        return "SIGPIPE";
    case SIGUSR1:
        return "SIGUSR1";
    case SIGUSR2:
        return "SIGUSR2";
    default:
        return "SIG" + std::to_string(number);
    }
}
#endif

} // namespace

EnvList inheritable_supervisor_env(const EnvList& env) {
    EnvList out;
    for (const auto& entry : env) {
        if (runtime_env::reserved(entry.first) || runtime_env::upper(entry.first)=="EXCUBITOR_MASTER_KEY") continue;
        if (entry.first == "INFISICAL_CLIENT_ID" || entry.first == "INFISICAL_CLIENT_SECRET") continue;
        out.push_back(entry);
    }
    return out;
}

void set_env(EnvList& env, const std::string& name, const std::string& value) {
    for (auto it = env.begin(); it != env.end();) {
        if (same_name(it->first, name)) it = env.erase(it);
        else ++it;
    }
    env.emplace_back(name, value);
}

EnvList merge_env(const EnvList& base, const EnvList& overrides) {
    EnvList out = base;
    for (const auto& [name, value] : overrides) {
        bool replaced = false;
        for (auto& entry : out) {
            if (same_name(entry.first, name)) {
                if (!replaced) {
                    entry = {name, value};
                    replaced = true;
                }
            }
        }
        if (!replaced) out.emplace_back(name, value);
        // Drop any further entries of the same name (Windows: differently cased duplicates).
        bool seen = false;
        out.erase(std::remove_if(out.begin(), out.end(),
                                 [&](const auto& entry) {
                                     if (!same_name(entry.first, name)) return false;
                                     if (!seen) {
                                         seen = true;
                                         return false;
                                     }
                                     return true;
                                 }),
                  out.end());
    }
    return out;
}

LifecycleDeps default_lifecycle_deps(db::Database& database, ProcessLogConfig log) {
    LifecycleDeps deps;
    deps.log = std::move(log);
    db::Database* db = &database;
    deps.record = [db](const std::string& code, const std::string& state, std::optional<long long> pid,
                       std::optional<long long> exit_code, std::optional<EpochMs> started_at) {
        update_instance_status(*db, code, state, pid, exit_code, started_at);
    };
    deps.record_executable = [db](const std::string& code, const std::optional<std::string>& executable) {
        record_instance_executable(*db, code, executable);
    };
    deps.raise_error_task = [db](const std::string& code, const std::string& summary, const std::optional<std::string>& excerpt) {
        // first_seen_at / last_seen_at are NOT NULL without a default (manager.ts).
        db->run("INSERT INTO error_tasks (id, service_instance_id, severity, summary, log_excerpt, first_seen_at, last_seen_at) "
                "SELECT ?1, si.id, 'fatal', ?2, ?3, unixepoch() * 1000, unixepoch() * 1000 "
                "FROM service_instances si JOIN services s ON s.id = si.service_id WHERE s.code = ?4 LIMIT 1",
                {random_uuid(), summary, excerpt ? db::Value(*excerpt) : db::Value(std::monostate{}), code});
    };
    deps.clear_port = [](const Json& service, std::optional<long long> managed_pid) {
        PortGuardDeps guard;
        guard.kill = [](long long pid) { tree_kill(pid); };
        guard.listeners = [&service] { return listeners_for_service(service, list_listeners()); };
        guard.sleep = [](std::chrono::milliseconds duration) { std::this_thread::sleep_for(duration); };
        clear_declared_port(code_of(service), integer_field(service, "port"), managed_pid, guard);
    };
    deps.prepare_env = [](const Json& service, const EnvList& env) { return prepare_spawn_env(service, env); };
    deps.version = [](const Json& service) { return service_runtime_version(service); };
    deps.resolve = [](const std::string& command, const std::optional<std::string>& cwd, const EnvList& env) {
        ResolveOptions options;
        options.cwd = cwd.value_or("");
        options.env = [env](const std::string& name) { return lookup_env(env, name); };
        options.is_file = [](const std::string& path) {
            std::error_code error;
            return std::filesystem::is_regular_file(lapilli::fs::from_utf8(path), error);
        };
        return resolve_executable(command, options);
    };
    deps.spawn_outside_job = [](const SpawnRequest& request) { return spawn_outside_job(request); };
    deps.spawn_child = spawn_service_process;
    deps.wait_child = [](long long pid) {
        ChildExit exit;
#ifndef _WIN32
        int status = 0;
        while (waitpid(static_cast<pid_t>(pid), &status, 0) < 0) {
            if (errno != EINTR) return exit;
        }
        if (WIFEXITED(status)) exit.code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) exit.signal = signal_name(WTERMSIG(status));
#else
        (void)pid;
#endif
        return exit;
    };
    deps.wait_identity = [](long long pid, EpochMs expected) {
        IdentityWaitOptions options;
        options.tolerance_ms = kBreakawayStartToleranceMs;
        options.timeout = kBreakawayIdentityWait;
        options.retry_interval = kBreakawayIdentityRetry;
        return wait_for_identity(pid, expected, options);
    };
    deps.is_alive = [](long long pid) { return is_pid_alive(pid); };
    deps.tree_kill = [](long long pid) { tree_kill(pid); };
    const ProcessLogConfig build_log = deps.log;
    deps.build = [build_log](const Json& service, const std::string& reason) {
        BuildDeps build;
        build.process_cwd = build_log.cwd;
        build.record = [build_log](const std::string& code, const LifecycleEvent& event) {
            append_lifecycle_event(build_log, code, event);
        };
        return run_service_build(service, reason, build);
    };
    deps.infisical = [](const Json& service) -> std::optional<Json> {
        const auto found = service.find("infisical");
        if (found == service.end() || !found->is_object()) return std::nullopt;
        return *found;
    };
    deps.stop = default_stop_deps(database);
    deps.now = [] {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    };
    return deps;
}

struct ProcessManager::Shared : std::enable_shared_from_this<ProcessManager::Shared> {
    Shared(ProcessRegistry& registry_ref, LifecycleDeps deps_value) : registry(registry_ref), deps(std::move(deps_value)) {
        if (!deps.restart_delay) {
            deps.restart_delay = [](long long previous) {
                const long long shift = std::min<long long>(previous, 15);
                return std::chrono::milliseconds(std::min<long long>(30000, 1000LL << shift));
            };
        }
        if (!deps.prepare_env) deps.prepare_env = [](const Json&, const EnvList& env) { return env; };
        if (!deps.supervisor_env) deps.supervisor_env = [] { return EnvList{}; };
    }

    ProcessRegistry& registry;
    LifecycleDeps deps;
    std::atomic<bool> closed{false};

    SpawnedProcess spawn(const Json& service, SpawnOptions options);
    SpawnedProcess spawn_reserved(const Json& service, const SpawnOptions& options, std::uint64_t generation);
    SpawnedProcess spawn_breakaway(const Json& service, const SpawnOptions& options, std::uint64_t generation,
                                   const EnvList& env, const std::optional<std::string>& cwd, const ResolvedCommand& resolved,
                                   const std::vector<std::string>& args, const std::string& version);
    SpawnedProcess spawn_child(const Json& service, const SpawnOptions& options, std::uint64_t generation, const EnvList& env,
                               const std::optional<std::string>& cwd, const ResolvedCommand& resolved,
                               const std::vector<std::string>& args, const LaunchPlan& plan, const std::string& version);
    void watch_child(const Json& service, const SpawnOptions& options, long long pid, std::uint64_t token);
    void on_exit(const Json& service, const ChildExit& exit, long long previous_restarts, const SpawnOptions& options,
                 bool intentional);
    void auto_restart(const Json& service, const SpawnOptions& options, long long previous_restarts, std::uint64_t generation);
    void record_spawn_failure(const std::string& code, const std::string& message, std::optional<long long> surviving_pid);
    void lifecycle(const std::string& code, const LifecycleEvent& event) { append_lifecycle_event(deps.log, code, event); }

    /** runtime native: the ownership record's third part, the executable the live pid runs. */
    void record_native_owner(const Json& service, long long pid, const std::string& command) {
        const auto runtime = service.find("runtime");
        if (runtime == service.end() || !runtime->is_string() || runtime->get<std::string>() != "native" || !deps.record_executable) return;
        try {
            deps.record_executable(code_of(service), process_executable_path(pid).value_or(command));
        } catch (const std::exception& error) {
            deps.error("failed to record the executable of " + code_of(service) + ": " + error.what());
        }
    }
    bool kill(const std::string& code);
};

ProcessManager::ProcessManager(ProcessRegistry& registry, LifecycleDeps deps)
    : registry_(registry), shared_(std::make_shared<Shared>(registry, std::move(deps))) {}

ProcessManager::~ProcessManager() {
    shared_->closed = true;
    registry_.notify_timers();
}

SpawnedProcess ProcessManager::spawn_service(const Json& service, SpawnOptions options) {
    return shared_->spawn(service, std::move(options));
}

bool ProcessManager::kill_service(const std::string& code) { return shared_->kill(code); }

SpawnedProcess ProcessManager::Shared::spawn(const Json& service, SpawnOptions options) {
    const std::string code = code_of(service);
    const std::uint64_t generation = registry.reserve(code, options.expected_generation);
    options.expected_generation = generation;
    struct Release {
        ProcessRegistry& registry;
        const std::string& code;
        std::uint64_t generation;
        ~Release() { registry.release(code, generation); }
    } release{registry, code, generation};
    return spawn_reserved(service, options, generation);
}

SpawnedProcess ProcessManager::Shared::spawn_reserved(const Json& service, const SpawnOptions& options, std::uint64_t generation) {
    const std::string code = code_of(service);
    if (registry.child(code)) throw SpawnError("service " + code + " is already spawned");
    const std::string runtime = string_field(service, "runtime").value_or("");
    if (!is_local_process_runtime(runtime)) throw LaunchError("spawnService: unsupported runtime " + runtime);

    // A lost earlier instance holding the declared port would make the new one die with
    // EADDRINUSE while the old code keeps serving (port_guard.hpp).
    const bool redis=code==local_redis::code;
    // Never kill, clear or adopt another Redis instance on a conflicting port.
    if (redis) local_redis::check_start(service,true);
    else deps.clear_port(service, registry.managed_pid(code));

    LaunchPlan plan = plan_launch(service);
    if (redis) {
        plan.args={"--bind","127.0.0.1","--port",std::to_string(service.at("port").get<int>()),
                   "--protected-mode","yes","--daemonize","no","--save","","--appendonly","no",
                   "--unixsocket","redis.sock","--unixsocketperm","700"};
    }
    assert_hot_reload_allowed(service, plan.hot_reload, options.allow_hot_reload);

    // The launch credential is issued after the build, right before the spawn; the issuer
    // secret is removed from the child's environment by prepare_env.
    EnvList inherited;
    if (!redis) inherited=inheritable_supervisor_env(deps.supervisor_env());
    if ((code=="cernere" || service.value("project_code","")=="Cr") && service.value("runtime","")=="native") {
        std::erase_if(inherited,[](const auto& entry){
            const auto name=runtime_env::upper(entry.first);
            return name!="PATH" && name!="HOME" && name!="LANG" && name!="TZ" && name!="SYSTEMROOT" &&
                   name!="TMP" && name!="TEMP" && name!="TMPDIR" && !name.starts_with("LC_");
        });
    }
    EnvList env = redis ? EnvList{} : deps.prepare_env(service,merge_env(inherited,options.env));
    const std::string version = deps.version(service);
    set_env(env, "EXCUBITOR_SERVICE_VERSION", version);
    set_env(env, "VITE_EXCUBITOR_SERVICE_VERSION", version);
    deps.info("service " + code + " runtime version " + version);

    // A stop or a shutdown may have superseded this start while the environment was prepared.
    if (!registry.is_current_running_generation(code, generation)) {
        throw ReservationError("service " + code + " start canceled by a newer lifecycle request");
    }
    deps.record(code, "pending", std::nullopt, std::nullopt, std::nullopt);
    if (!registry.is_current_running_generation(code, generation)) {
        throw ReservationError("service " + code + " start canceled by a newer lifecycle request");
    }

    if (runtime == "native") {
        if (const auto problem = native_exec_problem(plan.command)) throw LaunchError("service " + code + ": " + *problem);
    }
    const ResolvedCommand resolved = runtime == "app" || runtime == "native" ? ResolvedCommand{plan.command, false, {}}
                                                                            : deps.resolve(plan.command, plan.cwd, env);
    if (options.revalidate && deps.outside_job) throw std::runtime_error("runtime injection unavailable");
    if (deps.outside_job) return spawn_breakaway(service, options, generation, env, plan.cwd, resolved, plan.args, version);
    return spawn_child(service, options, generation, env, plan.cwd, resolved, plan.args, plan, version);
}

SpawnedProcess ProcessManager::Shared::spawn_breakaway(const Json& service, const SpawnOptions& options, std::uint64_t generation,
                                                       const EnvList& env, const std::optional<std::string>& cwd,
                                                       const ResolvedCommand& resolved, const std::vector<std::string>& args,
                                                       const std::string& version) {
    const std::string code = code_of(service);
    const ProcessLogPaths paths = ensure_process_log_paths(deps.log, code);
    SpawnRequest request;
    request.command = resolved.command;
    request.args = resolved.prefix_args;
    request.args.insert(request.args.end(), args.begin(), args.end());
    request.shell = resolved.shell;
    request.cwd = cwd;
    request.env = env;
    request.stdout_path = paths.stdout_path;
    request.stderr_path = paths.stderr_path;

    LifecycleEvent start;
    start.kind = LifecycleEvent::Kind::start;
    start.command = join_command(request.command, request.args);
    start.cwd = cwd;
    start.version = version;
    start.restart_count = options.initial_restart_count;
    start.strategy = request.shell ? "job-breakaway (shell)" : "job-breakaway";
    lifecycle(code, start);

    const EpochMs spawned_at = deps.now();
    long long pid = 0;
    try {
        pid = deps.spawn_outside_job(request);
    } catch (const std::exception& error) {
        record_spawn_failure(code, error.what(), std::nullopt);
        throw;
    }
    // Persisted first, as reconcile/adopt does: a supervisor that dies right here still finds it.
    deps.record(code, "pending", pid, std::nullopt, spawned_at);
    // The creation time can show up after the pid; retry the exact check for a while (fail closed).
    const IdentityOutcome outcome = deps.wait_identity(pid, spawned_at);
    if (outcome.result != IdentityOutcome::Result::ok) {
        // "Exited" and "unreadable" need opposite handling: say which.
        const bool exited = outcome.result == IdentityOutcome::Result::exited;
        const std::string message =
            exited ? "service " + code + " exited immediately after breakaway spawn (pid=" + std::to_string(pid) +
                         "); the process is gone — check " + paths.stderr_path
                   : "service " + code + " could not be verified after breakaway spawn (pid=" + std::to_string(pid) +
                         "); its identity was unreadable and the process may still be running — confirm and reclaim pid " +
                         std::to_string(pid) + " per design.md §17.4, then check " + paths.stderr_path;
        record_spawn_failure(code, message, pid);
        throw SpawnError(message);
    }
    if (!registry.is_current_running_generation(code, generation)) {
        try {
            deps.tree_kill(pid);
        } catch (const std::exception& error) {
            // A pid that could not be stopped is alive: keep it adopted so the reaper or the next stop finds it.
            registry.set_adopted(code, outcome.identity);
            registry.set_reservation_failure(code, error.what());
            throw;
        }
        try {
            deps.record(code, "stopped", std::nullopt, std::nullopt, std::nullopt);
        } catch (const std::exception& error) {
            deps.error("failed to record canceled breakaway spawn state for " + code + ": " + error.what());
        }
        throw ReservationError("service " + code + " start canceled by a newer lifecycle request");
    }
    registry.set_adopted(code, outcome.identity);
    deps.record(code, "running", pid, std::nullopt, outcome.identity.started_at);
    record_native_owner(service, pid, resolved.command);
    LifecycleEvent spawned;
    spawned.kind = LifecycleEvent::Kind::spawned;
    spawned.pid = pid;
    spawned.strategy = "job-breakaway";
    lifecycle(code, spawned);
    deps.info("service " + code + " spawned outside the supervisor job pid=" + std::to_string(pid));
    return {code, pid, outcome.identity.started_at, options.initial_restart_count, false};
}

SpawnedProcess ProcessManager::Shared::spawn_child(const Json& service, const SpawnOptions& options, std::uint64_t generation,
                                                   const EnvList& env, const std::optional<std::string>& cwd,
                                                   const ResolvedCommand& resolved, const std::vector<std::string>& args,
                                                   const LaunchPlan& plan, const std::string& version) {
    const std::string code = code_of(service);
    const ProcessLogPaths paths = ensure_process_log_paths(deps.log, code);
    LifecycleEvent start;
    start.kind = LifecycleEvent::Kind::start;
    start.command = join_command(plan.command, args);
    start.cwd = cwd;
    start.version = version;
    start.restart_count = options.initial_restart_count;
    start.strategy = "child";
    lifecycle(code, start);

    SpawnRequest request;
    request.command = resolved.command;
    request.args = resolved.prefix_args;
    request.args.insert(request.args.end(), args.begin(), args.end());
    request.shell = resolved.shell;
    request.cwd = cwd;
    request.env = env;
    request.stdout_path = paths.stdout_path;
    request.stderr_path = paths.stderr_path;
    long long pid = 0;
    EpochMs spawned_at = 0;
    try {
        if (options.revalidate) {
            options.revalidate();
            // A one-shot token must not reach process log files, even on child failure.
            request.stdout_path = request.stderr_path = "/dev/null";
        }
        pid = deps.spawn_child(request);
        spawned_at = deps.now();
    } catch (const std::exception& error) {
        record_spawn_failure(code, error.what(), std::nullopt);
        throw;
    }

    // The child is registered and watched at once, so its exit is never missed; a start that a
    // stop superseded meanwhile is stopped as an intentional stop.
    const std::uint64_t token = registry.add_child(code, pid, spawned_at, options.initial_restart_count);
    if (options.revalidate) {
        SpawnOptions finished;
        finished.restart_policy = "no";
        watch_child(service, finished, pid, token);
    } else {
        watch_child(service, options, pid, token);
    }
    deps.record(code, "pending", pid, std::nullopt, spawned_at);
    if (!registry.is_current_running_generation(code, generation)) {
        registry.set_intentional_stop(code, token, true);
        try {
            deps.tree_kill(pid);
        } catch (const std::exception& error) {
            registry.set_reservation_failure(code, error.what());
            throw;
        }
        registry.wait_child_exit(code, token, deps.termination_grace);
        throw ReservationError("service " + code + " start canceled by a newer lifecycle request");
    }

    LifecycleEvent spawned;
    spawned.kind = LifecycleEvent::Kind::spawned;
    spawned.pid = pid;
    spawned.strategy = "child";
    lifecycle(code, spawned);
    try {
        deps.record(code, "running", pid, std::nullopt, spawned_at);
        record_native_owner(service, pid, resolved.command);
    } catch (const std::exception& error) {
        // The process is real and its pending identity is persisted; reconcile adopts it later.
        deps.error("failed to promote spawned service " + code + " to running: " + error.what());
    }
    deps.info("service " + code + " spawned pid=" + std::to_string(pid));
    return {code, pid, spawned_at, options.initial_restart_count, true};
}

void ProcessManager::Shared::watch_child(const Json& service, const SpawnOptions& options, long long pid, std::uint64_t token) {
    std::thread([self = shared_from_this(), service, options, pid, token] {
        const ChildExit exit = self->deps.wait_child(pid);
        const std::string code = code_of(service);
        const auto entry = self->registry.child_exited(code, token);
        self->deps.info("service " + code + " process exited code=" + (exit.code ? std::to_string(*exit.code) : "null") +
                        " signal=" + exit.signal.value_or("null"));
        if (!entry) return;
        try {
            self->on_exit(service, exit, entry->restart_count, options, entry->intentional_stop);
        } catch (const std::exception& error) {
            self->deps.error("service " + code + " exit handling failed: " + error.what());
        }
    }).detach();
}

void ProcessManager::Shared::on_exit(const Json& service, const ChildExit& exit, long long previous_restarts,
                                     const SpawnOptions& options, bool intentional) {
    const std::string code = code_of(service);
    const std::string policy = options.restart_policy.value_or(string_field(service, "restart_policy").value_or("no"));
    const long long max = options.max_restart.value_or(integer_field(service, "max_restart").value_or(0));
    const bool clean = exit.code == std::optional<long long>(0) && !exit.signal;
    deps.record(code, intentional || clean ? "stopped" : "crashed", std::nullopt, exit.code, std::nullopt);
    if (intentional) return;
    const bool restart = policy == "always" || (policy == "on-failure" && !clean);
    if (!restart) return;
    if (previous_restarts + 1 > max) {
        deps.error("service " + code + " restart limit reached; opening error_task");
        deps.raise_error_task(code,
                              "restart limit reached (max=" + std::to_string(max) +
                                  ", exit_code=" + std::to_string(exit.code.value_or(-1)) +
                                  ", signal=" + exit.signal.value_or("none") + ")",
                              std::nullopt);
        return;
    }
    if (!registry.restarts_enabled() || registry.desired(code) != ProcessRegistry::DesiredState::running) return;
    const std::uint64_t generation = registry.desired_generation(code);
    const std::uint64_t timer = registry.add_restart_timer(code);
    const auto delay = deps.restart_delay(previous_restarts);
    std::thread([self = shared_from_this(), service, options, previous_restarts, generation, timer, code, delay] {
        if (!self->registry.wait_restart_timer(code, timer, delay)) return;
        if (self->closed || !self->registry.take_restart_timer(code, timer)) return;
        if (!self->registry.is_current_running_generation(code, generation)) return;
        try {
            self->auto_restart(service, options, previous_restarts, generation);
        } catch (const std::exception& error) {
            self->deps.error("service " + code + " auto-restart failed: " + error.what());
        }
    }).detach();
}

void ProcessManager::Shared::auto_restart(const Json& service, const SpawnOptions& options, long long previous_restarts,
                                          std::uint64_t generation) {
    const std::string code = code_of(service);
    if (!registry.is_current_running_generation(code, generation)) return;
    const EnvList env = options.env;
    assert_startup_env(service, deps.infisical(service), [&env](const std::string& name) { return lookup_env(env, name); });
    const ServiceBuildResult build = deps.build(service, "auto-restart");
    if (!build.result.ok) {
        deps.error("service " + code + " auto-restart build failed: " + build.command);
        const std::string& output = build.result.stderr_text.empty() ? build.result.stdout_text : build.result.stderr_text;
        deps.raise_error_task(code, "auto-restart build failed: " + build.command, tail_units(output, 2000));
        return;
    }
    if (!registry.is_current_running_generation(code, generation)) return;
    SpawnOptions next = options;
    next.initial_restart_count = previous_restarts + 1;
    next.expected_generation = generation;
    spawn(service, next);
}

void ProcessManager::Shared::record_spawn_failure(const std::string& code, const std::string& message,
                                                  std::optional<long long> surviving_pid) {
    const std::optional<long long> retained = surviving_pid && deps.is_alive(*surviving_pid) ? surviving_pid : std::nullopt;
    deps.error("service " + code + " spawn failed: " + message);
    LifecycleEvent failed;
    failed.kind = LifecycleEvent::Kind::start_failed;
    failed.message = message;
    failed.retained_pid = retained;
    lifecycle(code, failed);
    try {
        deps.record(code, "crashed", retained, std::nullopt, std::nullopt);
    } catch (const std::exception& error) {
        deps.error("failed to record spawn failure state for " + code + ": " + error.what());
    }
}

bool ProcessManager::Shared::kill(const std::string& code) {
    const bool pending = registry.has_reservation(code);
    const bool canceled = registry.mark_stopped(code);
    std::optional<std::string> failure;
    if (pending) failure = registry.wait_for_pending_spawn(code);

    if (const auto child = registry.child(code)) {
        registry.set_intentional_stop(code, child->token, true);
        try {
            deps.tree_kill(child->pid);
            if (!registry.wait_child_exit(code, child->token, deps.termination_grace)) {
                throw StopError("service " + code + " pid=" + std::to_string(child->pid) + " did not terminate");
            }
        } catch (const StopError&) {
            registry.set_intentional_stop(code, child->token, false);
            throw;
        } catch (const std::exception& error) {
            registry.set_intentional_stop(code, child->token, false);
            throw StopError(error.what());
        }
        return true;
    }
    if (registry.is_adopted(code)) return process::kill_service(registry, code, deps.stop);
    if (failure) throw StopError(*failure);
    return canceled;
}

} // namespace excubitor::process
