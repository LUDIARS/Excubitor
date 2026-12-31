// Domain: local-control
#include "supervisor/settings.hpp"
#include "supervisor/local_keys.hpp"
#include "common/json_fields.hpp"
#include "process/port_rules.hpp"
#include "process/service_version.hpp"
#include "supervisor/unit_operations.hpp"
#include "supervisor/unit_store.hpp"
#include "common/local_redis.hpp"
#include "supervisor/vault_peer.hpp"
#include <atomic>
#include "supervisor/local_control_supervisor.hpp"
#include "common/service_port.hpp"
#include <boost/asio/ip/tcp.hpp>

#include "catalog/loader.hpp"
#include "memory/summary_catalog.hpp"
#include "catalog/root_catalog.hpp"
#include "catalog/roots.hpp"
#include "common/node_path.hpp"
#include "process/breakaway.hpp"
#include "daily/daily_runtime.hpp"
#include "daily/daily_scheduler.hpp"
#include "daily/daily_store.hpp"
#include "db/excubitor_schema.hpp"
#include "local_control/client.hpp"
#include "local_control/endpoint.hpp"
#include "local_control/daily.hpp"
#include "supervisor/log_view.hpp"
#include "supervisor/response.hpp"
#include "backend/daily_save.hpp"
#include "process/executable_resolver.hpp"
#include "process/git_head.hpp"
#include "process/identity.hpp"
#include "process/inject.hpp"
#include "process/instances.hpp"
#include "process/launch_credential.hpp"
#include "process/lifecycle.hpp"
#include "process/process_log.hpp"
#include "process/reconcile.hpp"
#include "process/registry.hpp"
#include "process/topology.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/config_store.hpp"
#include "secrets/domain_root.hpp"
#include "secrets/master_key.hpp"
#include "supervisor/adopted_reaper.hpp"
#include "supervisor/catalog_runtime.hpp"
#include "supervisor/runtime_env.hpp"
#include "supervisor/dispatcher.hpp"
#include "supervisor/launch.hpp"
#include "supervisor/server.hpp"
#include "supervisor/service_executor.hpp"
#include "supervisor/state_store.hpp"
#include "supervisor/supervisor_version.hpp"
#include "vault/vault.hpp"

#include <lapilli/fs.hpp>

#include <filesystem>
#include <future>
#include <mutex>
#include <stdexcept>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace excubitor::supervisor {
namespace {

long long epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

/** os.hostname(). */
std::string host_name() {
#ifdef _WIN32
    wchar_t buffer[256];
    DWORD size = 256;
    if (GetComputerNameExW(ComputerNameDnsHostname, buffer, &size)) return env::narrow(std::wstring(buffer, size));
    return "localhost";
#else
    char buffer[256] = {};
    if (gethostname(buffer, sizeof(buffer) - 1) == 0) return buffer;
    return "localhost";
#endif
}

constexpr const char* kLogger = "excubitor.local-control";

std::string message_of(const std::exception_ptr& error) {
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& e) {
        return e.what();
    } catch (...) {
        return "unknown error";
    }
}

Json err_field(const std::string& message) {
    Json fields = Json::object();
    fields["err"] = message;
    return fields;
}

process::EnvList env_list_of(const Json& env) {
    process::EnvList out;
    if (!env.is_object()) return out;
    for (const auto& item : env.items()) {
        if (item.value().is_string()) out.emplace_back(item.key(), item.value().get<std::string>());
    }
    return out;
}

bool file_exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(lapilli::fs::from_utf8(path), ec);
}

} // namespace

struct LocalControlSupervisor::Impl {
    LocalControlSupervisorOptions options;
    const env::Reader& env;

    std::mutex lifecycle;
    bool started = false;

    std::unique_ptr<db::Database> database;
    std::unique_ptr<process::ProcessRegistry> registry;
#ifdef __linux__
    settings::Delivery delivered;
#endif
    process::LifecycleDeps lifecycle_deps;
    std::unique_ptr<process::ProcessManager> manager;
    std::unique_ptr<StateStore> state;
    std::unique_ptr<CatalogRuntime> catalog;
    std::shared_ptr<memory::SummaryCatalog> summary_catalog;
    std::unique_ptr<ExcubitorBackendController> backend;
    std::unique_ptr<ServiceExecutor> executor;
    std::unique_ptr<UnitStore> unit_store;
    std::unique_ptr<UnitOperations> unit_operations;
    std::unique_ptr<Dispatcher> dispatcher;
    std::unique_ptr<Server> server;
    std::unique_ptr<AdoptedProcessReaper> reaper;
    std::unique_ptr<daily::DailyStore> daily_store;
    std::unique_ptr<daily::DailyScheduler> scheduler;
    std::atomic<bool> schedule_ready{false};

    // What the last catalog refresh published (setGlobalEnv / setTopologyFromCatalog).
    std::mutex published_mutex;
    Json global_env = Json::object();
    Json topology = Json::object();

    explicit Impl(LocalControlSupervisorOptions value)
        : options(std::move(value)), env(options.env != nullptr ? *options.env : env::process_reader()) {
        if (!options.now) options.now = process::iso_now;
        if (options.endpoint.empty()) options.endpoint = local_control::endpoint(env, env::current_uid());
        if (!options.fetch) options.fetch = [](const lapilli::http::ClientRequest& request) { return lapilli::http::fetch(request); };
    }

    // ----- logging -------------------------------------------------------------------------------

    void log(int level, const std::string& message, const Json& fields = Json::object()) const {
        if (options.log != nullptr) options.log->write(level, kLogger, fields, message);
    }

    // ----- the services' environment -------------------------------------------------------------

    bool owns_runtime(const Request& request) {
#ifdef __linux__
        if (!backend || request.peer_pid<=0 || !request.operation_id.starts_with("chain-") ||
            request.operation_id.size()!=70 || !request.actor.starts_with("concordia:")) return false;
        const auto status=backend->status();
        return status.at("state")=="running" && status.at("desired_state")=="running" &&
               status.at("pid")==request.peer_pid;
#else
        (void)request;
        return false;
#endif
    }

    void check_runtime(const Json& service,const Request& request,bool consume) {
        if (!owns_runtime(request) || service.contains("cernere_launch_credentials"))
            throw std::runtime_error("runtime injection denied");
        if (!service.contains("ephemeral_env")) return;
        secrets::MasterKeys keys(env);
        secrets::ConfigStore config(env,keys);
        verify_runtime(service,request,config,consume);
    }

    /** resolveInjectEnv, with config.enc and the Vault read afresh. */
    process::EnvList inject_env(const Json& service, const Json* runtime=nullptr) {
        if (service.value("code","")==local_redis::code) return {};
        secrets::MasterKeys keys(env);
        secrets::ConfigStore config(env, keys);
        vault::Vault shared(secrets::vault_dir(env));
        std::vector<std::string> warnings;
        process::InjectContext context;
        context.env = &env;
        context.cwd = options.root_dir;
        context.ars_root = catalog::ars_root(env, options.root_dir);
        {
            std::lock_guard lock(published_mutex);
            context.global_env = global_env;
            context.topology = topology;
        }
        context.config = &config;
        context.master_keys = &keys;
        context.vault = &shared;
        context.warnings = &warnings;
        vault::PeerSource source;
        source.fetch = [&](const auto& id, const auto& code) {
            return fetch_peer_env(*database, env, keys, id, code);
        };
        source.notice = [this](const char* event, const std::string& code, std::int64_t fetched) {
            log(40, event, Json{{"code",code},{"fetched_at",fetched}});
        };
        context.peer_source = &source;
        context.runtime_env = runtime;
        Json configured=service;
#ifdef __linux__
        if (env.get("EXCUBITOR_SETTINGS")=="1" && service.value("runtime","")=="native")
            configured=settings::applied(service,config,shared);
#endif
        const Json resolved = process::resolve_inject_env(configured, context);
        for (const auto& warning : warnings) log(40, warning);
        return env_list_of(resolved);
    }

    /** resolveServiceInfisical: config.enc's service map entry, else the catalog's own. */
    std::optional<Json> infisical(const Json& service) {
        try {
            secrets::MasterKeys keys(env);
            secrets::ConfigStore config(env, keys);
            if (const auto code = service.find("code"); code != service.end() && code->is_string()) {
                if (auto mapped = config.service_infisical(code->get<std::string>())) return mapped;
            }
        } catch (const std::exception& error) {
            log(40, "config store unreadable for the service map", err_field(error.what()));
        }
        const auto found = service.find("infisical");
        if (found == service.end() || !found->is_object()) return std::nullopt;
        return *found;
    }

    /** loadBackendReadinessTimeout: env, then settings.backendReadinessTimeoutMs, then 90 s. */
    long long readiness_timeout_ms() {
        Json configured = nullptr;
        std::optional<std::string> read_failure;
        try {
            secrets::MasterKeys keys(env);
            secrets::ConfigStore config(env, keys);
            const Json& value = config.value();
            if (const auto settings = value.find("settings"); settings != value.end() && settings->is_object()) {
                if (const auto timeout = settings->find("backendReadinessTimeoutMs"); timeout != settings->end()) configured = *timeout;
            }
        } catch (const std::exception& error) {
            read_failure = std::string("config: config store unreadable: ") + error.what();
        }
        auto resolution = resolve_backend_readiness_timeout(env.get("EXCUBITOR_BACKEND_READINESS_TIMEOUT_MS"), configured);
        if (read_failure) resolution.ignored.push_back(*read_failure);
        for (const auto& ignored : resolution.ignored) {
            Json fields = Json::object();
            fields["detail"] = ignored;
            log(40, "ignoring invalid Excubitor backend readiness timeout", fields);
        }
        return resolution.value;
    }

    // ----- the catalog ---------------------------------------------------------------------------

    // Each fragment's last-known-good copy (fragments.ts fileCache). Only load_catalog touches it,
    // and CatalogRuntime runs refreshes one at a time.
    catalog::FragmentCache fragment_cache;

    Json load_catalog() {
        if (options.load_catalog) return options.load_catalog();
        auto loaded = catalog::load_root_catalog(env, options.root_dir, &fragment_cache);
        for (const auto& warning : loaded.warnings) log(40, warning);
        return std::move(loaded.catalog);
    }

    void publish_catalog(const Json& value) {
        std::vector<std::string> warnings;
        Json next_topology = process::topology_from_catalog(value, env, warnings);
        for (const auto& warning : warnings) log(40, warning);
        Json next_global = Json::object();
        if (const auto global = value.find("global"); global != value.end() && global->is_object()) {
            if (const auto genv = global->find("env"); genv != global->end() && genv->is_object()) next_global = *genv;
        }
        std::lock_guard lock(published_mutex);
        topology = std::move(next_topology);
        global_env = std::move(next_global);
        if (summary_catalog) summary_catalog->publish(value);
    }

    // ----- assembly ------------------------------------------------------------------------------

    void build_process_side() {
        db::Database& db = *database;
        process::RegistryHooks hooks;
        hooks.record_crashed = [&db](const std::string& code) { process::mark_instance_crashed(db, code); };
        registry = std::make_unique<process::ProcessRegistry>(hooks);

        process::ProcessLogConfig log_config;
        log_config.dir_env = env.get("EXCUBITOR_PROCESS_LOG_DIR");
        log_config.max_mb_env = env.get("EXCUBITOR_PROCESS_LOG_MAX_MB");
        log_config.cwd = options.root_dir;
        log_config.warn = [this](const std::string& message) { log(40, message); };
        lifecycle_deps = process::default_lifecycle_deps(db, log_config);
#ifdef __linux__
        if (env.get("EXCUBITOR_SETTINGS")=="1") {
            lifecycle_deps.spawn_child=[this,spawn=lifecycle_deps.spawn_child](const process::SpawnRequest& request){
                const auto pid=spawn(request);
                delivered.launched(pid,request.env);
                return pid;
            };
            lifecycle_deps.wait_child=[this,wait=lifecycle_deps.wait_child](long long pid){
                const auto result=wait(pid);
                delivered.exited(pid);
                return result;
            };
        }
#endif
        auto fetch = options.fetch;
        lifecycle_deps.prepare_env = [fetch](const Json& service, const process::EnvList& base) {
            process::LaunchCredentialOptions credential;
            credential.fetch = fetch;
            try {
                return process::prepare_spawn_env(service, base, credential);
            } catch (const std::exception& error) {
                throw process::LaunchCredentialError(error.what());
            }
        };
        lifecycle_deps.infisical = [this](const Json& service) { return infisical(service); };
        lifecycle_deps.info = [this](const std::string& message) { log(30, message); };
        lifecycle_deps.error = [this](const std::string& message) { log(50, message); };
        manager = std::make_unique<process::ProcessManager>(*registry, lifecycle_deps);

        CatalogRuntimeDeps catalog_deps;
        catalog_deps.load = [this] { return load_catalog(); };
        catalog_deps.sync = [&db](const Json& value) { sync_catalog(db, value, [] { return local_control::random_uuid(); }); };
        catalog_deps.publish = [this](const Json& value) { publish_catalog(value); };
        catalog = std::make_unique<CatalogRuntime>(catalog_deps);

        ServiceExecutorDeps deps;
        deps.runtime_env = [this](const Json& service,const Request& request) {
            check_runtime(service,request,false);
            return inject_env(service,&request.runtime.at("env"));
        };
        deps.revalidate = [this](const Json& service,const Request& request,bool consume) {
            check_runtime(service,request,consume);
        };
        deps.catalog = [this] { return catalog->refresh(); };
        deps.registry = registry.get();
        deps.database = &db;
        deps.stop = process::default_stop_deps(db);
        deps.kill_port = default_kill_port_deps();
        deps.manager = manager.get();
        deps.inject_env = [this](const Json& service) { return inject_env(service); };
        deps.infisical = [this](const Json& service) { return infisical(service); };
        deps.build = lifecycle_deps.build;
        deps.claude = default_claude_cli_deps();
        deps.probe = [ask = daily::default_health_probe_deps(options.fetch)](const Json& service) -> std::optional<HealthAnswer> {
            const Json* health = fields::member(service, "health");
            const bool configured = health != nullptr && !fields::text_or_empty(*health, "type").empty();
            if (!configured && process::managed_ports_for_service(service).empty()) return std::nullopt;
            return HealthAnswer{daily::probe_service_health(service, ask, std::chrono::milliseconds(2000)), {}};
        };
        deps.wait = [this](std::chrono::milliseconds time) {
            const auto until = std::chrono::steady_clock::now() + time;
            while (!dispatcher->closing()) {
                const auto left = until - std::chrono::steady_clock::now();
                if (left <= std::chrono::steady_clock::duration::zero()) return true;
                std::this_thread::sleep_for((std::min<std::chrono::steady_clock::duration>)(left, std::chrono::milliseconds(100)));
            }
            return false;
        };
        deps.now_ms = epoch_ms;
        deps.log_error = [this](const std::string& message) { log(50, message); };
        executor = std::make_unique<ServiceExecutor>(deps);

        UnitOperationsDeps units;
        units.store = unit_store.get();
        units.execute = [this](const Request& request, UnitLog& told) { return executor->operate(request, told); };
        units.checkout = [this](const std::string& code) -> std::optional<std::string> {
            const auto service = catalog->service(code);
            const auto directory = service ? process::version_directory(*service) : std::nullopt;
            const auto checkout = directory ? process::locate_git_checkout(*directory) : std::nullopt;
            return checkout ? std::optional(checkout->worktree_root) : std::nullopt;
        };
        units.now_ms = epoch_ms;
        units.log_error = [this](const std::string& message) { log(50, message); };
        unit_operations = std::make_unique<UnitOperations>(units);
    }

    void build_backend() {
        BackendDeps deps;
        if (options.backend) {
            deps = *options.backend;
        } else {
            process::ProcessLogConfig log_config;
            log_config.dir_env = env.get("EXCUBITOR_PROCESS_LOG_DIR");
            log_config.max_mb_env = env.get("EXCUBITOR_PROCESS_LOG_MAX_MB");
            log_config.cwd = options.root_dir;
            BackendLaunchConfig launch;
            launch.root_dir = options.root_dir;
            process::ResolveOptions resolve;
            resolve.cwd = options.root_dir;
            resolve.env = [this](const std::string& name) { return env.get(name); };
            resolve.is_file = [](const std::string& path) {
                std::error_code ec;
                return std::filesystem::is_regular_file(lapilli::fs::from_utf8(path), ec);
            };
            launch.stdout_path = process::process_log_file(log_config, "excubitor-backend", "stdout");
            launch.stderr_path = process::process_log_file(log_config, "excubitor-backend", "stderr");
            launch.port = required_service_port(env.get("EXCUBITOR_PORT"));
            std::string runtime_error;
            try {
                launch.native_backend_path = select_native_backend(process::current_executable_path(),
                                                                   resolve.is_file);
            } catch (const std::invalid_argument& error) {
                runtime_error = error.what();
            }
            log(30, "Excubitor backend runtime",
                Json{{"backend", launch.native_backend_path}});
            deps = default_backend_deps(launch);
            if (!runtime_error.empty()) {
                deps.spawn = [runtime_error](const std::string&) -> long long { throw std::runtime_error(runtime_error); };
            }
        }
        // Returning after the write lets the controller wait for the durable pid / token.
        deps.on_status = [this](const Json& status) { state->record_excubitor(status); };
        deps.on_error = [this](const std::string& message) { log(50, "Excubitor backend lifecycle error", err_field(message)); };
        deps.readiness_timeout_ms = [this] { return readiness_timeout_ms(); };
        deps.on_readiness = [this](const BackendReadinessEvent& event) {
            Json fields = Json::object();
            fields["pid"] = event.pid ? Json(*event.pid) : Json(nullptr);
            if (event.kind == "extended") {
                fields["readiness_timeout_ms"] = event.timeout_ms;
                fields["last_error"] = event.last_error;
                log(40, "Excubitor backend readiness timeout reached while the process is alive; extending once", fields);
                return;
            }
            fields["startup_ms"] = event.startup_ms;
            fields["startup_sec"] = static_cast<double>((event.startup_ms + 50) / 100) / 10.0;
            log(30, "Excubitor backend became ready", fields);
        };
        backend = std::make_unique<ExcubitorBackendController>(deps);
    }

    Dispatch read_labels(const Request& request) {
        const auto unavailable=[&] {
            return Dispatch{failed_response(request.operation_id,"LOGS_UNAVAILABLE","logs unavailable"),{}};
        };
#ifdef __linux__
        try {
            const auto& code=request.code;
            if (!schedule_ready.load() || dispatcher->closing() || request.peer_pid<=0 ||
                !local_control::log_code(code) || request.operation_id.size()!=101 ||
                env.get("EXCUBITOR_LOG_SAFE_MODE")=="1" ||
                !env.get("EXCUBITOR_PROCESS_LOG_DIR").value_or("").empty()) return unavailable();
            const auto owner=[&] {
                const auto status=backend->status();
                return status.at("state")=="running" && status.at("desired_state")=="running" &&
                    status.at("pid")==request.peer_pid && status.at("instance_token").is_string() &&
                    request.operation_id==local_control::log_request_id(request.operation_id.substr(0,36),
                        status.at("instance_token").get<std::string>(),code);
            };
            if (!owner()) return unavailable();
            const auto service=catalog->service(code);
            if (!service || !local_control::visible_process(*service,code)) return unavailable();
            const auto data=log_view::snapshot(options.root_dir,code);
            if (data && schedule_ready.load() && !dispatcher->closing() && owner() && catalog->service(code)==service)
                return {completed_response(request.operation_id,*data),{}};
        } catch (...) {}
#endif
        return unavailable();
    }

    Dispatch settings_request(const Request& request) {
#ifdef __linux__
        try {
            if (env.get("EXCUBITOR_SETTINGS")=="1" && schedule_ready.load() && !dispatcher->closing() &&
                request.peer_pid>0 && !daily_active() && !safe_mode()) {
                const auto status=backend->status();
                const bool owner=status.at("state")=="running" && status.at("desired_state")=="running" &&
                                 status.at("pid")==request.peer_pid;
                secrets::MasterKeys keys(env);
                secrets::ConfigStore config(env,keys);
                vault::Vault shared(secrets::vault_dir(env));
                std::unique_ptr<TargetQueue::Turn> turn;
                auto check_stopped=[&] {
                    if (!turn) turn=dispatcher->operations().try_turn("service:concordia");
                    const auto live=backend->status();
                    settings::require(turn && owner && schedule_ready.load() && !dispatcher->closing() &&
                        !daily_active() && !safe_mode() && live.at("state")=="running" &&
                        live.at("desired_state")=="running" && live.at("pid")==request.peer_pid &&
                        !registry->is_managed("concordia") && !registry->has_reservation("concordia") &&
                        registry->desired("concordia")!=process::ProcessRegistry::DesiredState::running);
                    secrets::MasterKeys fresh_keys(env);
                    secrets::ConfigStore fresh(env,fresh_keys);
                    settings::require(fresh.value()==config.value());
                    const auto& token=request.parameters.at("token").get_ref<const std::string&>();
                    if (request.parameters.at("op")==settings::approval) settings::authorization(env,token);
                    else settings::authenticate(fresh,token,env);
                };
                const Json provided=[this] {
                    std::lock_guard lock(published_mutex);
                    return process::provided_env(global_env,topology);
                }();
                auto reply=settings::handle(request,config,shared,*database,
                    [this](const std::string& code){return catalog->service(code);},owner,
                    [this](const std::string& code)->std::optional<long long>{
                        return registry->validate(code) ? registry->managed_pid(code) : std::nullopt;
                    },env.get("EXCUBITOR_RESTRICTED")=="1",delivered,check_stopped,env,provided);
                return {completed_response(request.operation_id,reply),{}};
            }
        } catch (...) {}
#endif
        return {failed_response(request.operation_id,"DENIED","settings denied"),{}};
    }

    void build_dispatcher() {
        Host host;
        host.operate = [this](const Request& request, TargetQueue& queue, const TellUnits& tell) {
            if (!request.runtime.is_null() && !owns_runtime(request))
                return failed_response(request.operation_id,"OPERATION_FAILED","runtime injection denied");
            return unit_operations->run(request, queue, tell);
        };
        host.execute_service = [this](const Request& request) { return executor->execute(request); };
        host.excubitor = [this](const std::string& action) -> Json {
            if (action == "start") return backend->start();
            if (action == "stop") return backend->stop();
            if (action == "restart") return backend->restart();
            if (action == "status") return backend->status();
            throw std::runtime_error("action " + action + " is invalid for Excubitor");
        };
        host.owns_schedule = [this](const Request& request) {
            if (request.peer_pid<=0 || !backend || !daily_store || !schedule_ready.load() || request.operation_id.size()!=101)
                return false;
            const auto status=backend->status();
            if (status.at("state")!="running" || status.at("desired_state")!="running" ||
                status.at("pid")!=request.peer_pid || !status.at("instance_token").is_string()) return false;
            const auto generation=status.at("instance_token").get<std::string>();
            return !generation.empty() && request.operation_id==local_control::schedule_id(
                request.operation_id.substr(0,36),generation,request.parameters);
        };
        host.save_schedule = [this](const Request& request) {
            const auto path=node_path::join(node_path::join(options.root_dir,"data"),"excubitor.sqlite");
            const auto result=excubitor::backend::supervised_daily_save(path,lapilli::json::stringify(request.parameters));
            if (result.status==400) return failed_response(request.operation_id,"INVALID_SETTINGS","invalid schedule");
            if (result.status==409) return failed_response(request.operation_id,"RECOVERY_PENDING","recovery pending");
            if (result.status!=200) return failed_response(request.operation_id,"SAVE_UNAVAILABLE","schedule unavailable");
            auto response=completed_response(request.operation_id,nullptr);
            response.erase("payload");
            return response;
        };
        host.daily_update_active = [this] { return daily_active(); };
        host.now = options.now;
        host.log_error = [this](const std::string& message) { log(50, message); };
        dispatcher = std::make_unique<Dispatcher>(*state, host);

        ServerOptions server_options;
        server_options.endpoint = options.endpoint;
        server_options.handler = [this](const Request& request) { if (request.action=="process-log-read") return read_labels(request);
            if (request.action=="service-settings") return settings_request(request);
            return dispatcher->dispatch(request); };
        server_options.unit_handler = [this](const Request& request, const TellUnits& tell) { return dispatcher->dispatch(request, tell); };
        server_options.on_error = [this](const std::string& message) { log(50, "local-control IPC error", err_field(message)); };
        server = std::make_unique<Server>(server_options);
    }

    void build_reaper() {
        AdoptedReaperOptions reap;
        reap.queue = &dispatcher->operations();
        reap.refresh_catalog = [this] { catalog->refresh(); };
        reap.service = [this](const std::string& code) { return catalog->service(code); };
        reap.interval = options.reap_interval;
        reap.list_adopted = [this] { return registry->adopted_codes(); };
        reap.is_adopted = [this](const std::string& code) { return registry->is_adopted(code); };
        reap.should_recover = [this](const std::string& code) {
            return !daily_active() && registry->desired(code) == process::ProcessRegistry::DesiredState::running;
        };
        reap.validate_managed = [this](const std::string& code) { return registry->validate(code); };
        reap.control = [this](const Json& service, const std::string& actor) { executor->control(service, "start", actor); };
        reap.on_error = [this](const std::string& message, const std::optional<std::string>& code) {
            Json fields = err_field(message);
            fields["code"] = code ? Json(*code) : Json(nullptr);
            log(50, "adopted process recovery failed", fields);
        };
        reaper = std::make_unique<AdoptedProcessReaper>(reap);
    }

    // ----- start / close -------------------------------------------------------------------------

    /** detectSafeMode(): the service runner always sets EXCUBITOR_SERVICE_MODE=1. */
    bool safe_mode() const {
        return env.get("EXCUBITOR_SERVICE_MODE") != std::optional<std::string>("1") &&
               env.get("EXCUBITOR_SAFE_MODE") == std::optional<std::string>("1");
    }

    /** activeDailyRun() !== null. */
    bool daily_active() {
        if (!daily_store) return false;
        try {
            return daily_store->active_run().has_value();
        } catch (const std::exception& error) {
            log(50, "daily update state unreadable", err_field(error.what()));
            return false;
        }
    }

    void build_scheduler() {
        daily::DailyRuntimeHooks hooks;
        hooks.catalog = [this] { return catalog->refresh(); };
        hooks.backend_running = [this] { return backend->status().value("state", std::string()) == "running"; };
        hooks.backend_start = [this] { backend->start(); };
        hooks.backend_stop = [this] { backend->stop(); };
        hooks.validate_managed = [this](const std::string& code) { return registry->validate(code); };
        hooks.control = [this](const Json& service, const std::string& action, const std::string& actor) {
            return executor->control(service, action, actor);
        };
        hooks.health = daily::default_health_probe_deps(options.fetch);
        hooks.process_cwd = options.root_dir;

        daily::DailySchedulerOptions schedule;
        schedule.store = daily_store.get();
        schedule.root = catalog::ars_root(env, options.root_dir);
        schedule.self_root = options.root_dir;
        schedule.runtime = daily::make_daily_runtime(hooks);
        schedule.drain_controls = [this] {
            while (!dispatcher->drain_for(std::chrono::hours(1))) {
            }
        };
        schedule.now_iso = options.now;
        schedule.new_id = [] { return local_control::random_uuid(); };
        schedule.safe_mode = [this] { return safe_mode(); };
        schedule.log_error = [this](const std::string& message) { log(50, message); };
        schedule.notify = [this](Json& run, const std::string& detail) {
            daily::DailyNotifyDeps deps;
            deps.database = database.get();
            deps.hostname = host_name();
            deps.fetch = options.fetch;
            deps.now_ms = [] {
                return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            };
            deps.discord = [this]() -> std::optional<daily::DiscordConfig> {
                try {
                    secrets::MasterKeys keys(env);
                    secrets::ConfigStore config(env, keys);
                    return daily::discord_config(env.get("EXCUBITOR_DISCORD_WEBHOOK_URL"), config.value());
                } catch (const std::exception& error) {
                    log(50, "Discord notification settings unreadable", err_field(error.what()));
                    return std::nullopt;
                }
            };
            deps.log_error = [this](const std::string& message, const Json& fields) {
                if (options.log != nullptr) options.log->write(50, "excubitor.daily-update", fields, message);
            };
            daily::notify_daily_failure(run, detail, deps);
        };
        scheduler = std::make_unique<daily::DailyScheduler>(schedule);
    }

    void initialize_catalog_now() {
        CatalogStartup startup;
        startup.reconcile = [this](const Json& value) {
            const auto result = process::reconcile_processes(value, *registry, *database,
                                                             process::default_port_adoption_deps(*registry, *database));
            Json fields = Json::object();
            fields["adopted"] = result.adopted;
            fields["crashed"] = result.crashed;
            fields["adopted_by_port"] = result.adopted_by_port;
            log(30, "reconcile complete", fields);
        };
        startup.safe_mode = [this] { return safe_mode(); };
        startup.autostart = [this](const Json& value, const std::function<bool()>& should_stop) {
            AutostartDeps deps;
            deps.prefs = read_autostart_prefs(*database);
            deps.is_managed = [this](const std::string& code) { return registry->is_managed(code); };
            deps.inject_env = [this](const Json& service) { return inject_env(service); };
            deps.spawn = [this](const Json& service, const process::EnvList& service_env) {
                process::SpawnOptions spawn;
                spawn.env = service_env;
                manager->spawn_service(service, spawn);
            };
            deps.should_stop = should_stop;
            deps.on_failure = [this](const std::string& code, const std::string& message) {
                Json fields = err_field(message);
                fields["code"] = code;
                log(50, "autostart failed", fields);
            };
            const auto result = run_autostart(value, deps);
            Json fields = Json::object();
            fields["started"] = result.started;
            fields["skipped"] = result.skipped;
            fields["failed"] = result.failed;
            log(30, "autostart complete", fields);
        };
        startup.auto_launch = [this](const Json& value, const std::function<bool()>& should_stop) {
            const auto profile = read_launch_profile(*database);
            if (!profile.configured || !profile.auto_launch || profile.selection.empty()) return;
            StartSelectionOptions launch;
            launch.actor = "supervisor-auto-launch";
            launch.control = [this](const Json& service, const std::string& action, const std::string& actor) {
                return executor->control(service, action, actor);
            };
            launch.preflight.exists = file_exists;
            launch.preflight.inject_env = [this](const Json& service) { return inject_env(service); };
            launch.preflight.infisical = [this](const Json& service) { return infisical(service); };
            launch.corpus_prefs = read_corpus_prefs(*database);
            launch.should_stop = should_stop;
            const auto results = start_selection(value, profile.selection, launch);
            int ok = 0;
            int skipped = 0;
            for (const auto& item : results) {
                ok += item.ok ? 1 : 0;
                skipped += item.skipped ? 1 : 0;
            }
            Json fields = Json::object();
            fields["started"] = ok;
            fields["skipped"] = skipped;
            log(30, "startSelection complete", fields);
        };
        const auto should_stop = [this] { return dispatcher->closing(); };
        initialize_catalog(*catalog, startup, should_stop, daily_active());
    }

    void start() {
        std::lock_guard guard(lifecycle);
        if (started) return;
        // State and the DB come first so the dispatcher, the server and the backend have them;
        // nothing is written before the endpoint (the single-writer lock) is held.
        state = std::make_unique<StateStore>(node_path::join(node_path::join(options.root_dir, "data"), "local-control-state.json"));
        unit_store = std::make_unique<UnitStore>(node_path::join(node_path::join(options.root_dir, "data"), "local-control-units.json"));
        // The dispatcher, the server and the backend need only the state file.
        build_backend();
        build_dispatcher();
        server->listen();
        started = true;
        try {
            if (!options.backend) {
                // Never contact an unrelated occupant. A previously recorded child
                // must instead pass the existing recovery identity checks.
                if (!state->has_recorded_backend()) {
                    boost::asio::io_context ctx;
                    boost::asio::ip::tcp::acceptor check(ctx);
                    check.open(boost::asio::ip::tcp::v4());
#ifndef _WIN32
                    check.set_option(boost::asio::socket_base::reuse_address(true));
#endif
                    check.bind({boost::asio::ip::address_v4::loopback(),
                                static_cast<unsigned short>(required_service_port(env.get("EXCUBITOR_PORT")))});
                    check.listen();
                }
            }
            if (!options.backend) {
                // Reject invalid external port references before SQLite or an autostart.
                const auto startup=load_catalog();
                (void)process::build_topology_env(startup,{});
            }
            open_database();
            build_process_side();
            build_reaper();
            const std::string started_at = options.now();
            state->initialize(options.pid, started_at);
            const auto problem = unit_store->initialize(epoch_ms(), interrupted_response);
            if (problem) log(40, "the record of the last service operations is not whole", err_field(*problem));
            publish_supervisor_version(options.root_dir, options.pid, started_at, process::read_head_hash(options.root_dir));
        } catch (...) {
            const auto error = std::current_exception();
            dispatcher->fail_startup(message_of(error));
            server->close();
            started = false;
            reset_owned();
            std::rethrow_exception(error);
        }
        // The first HTTP observation reads services from SQLite. Seed it under
        // the existing writer lock before starting the backend. Re-read after
        // recovery: the catalog can change while waiting for readiness.
        try {
            catalog->refresh();
        } catch (const std::exception&) {
            log(50, "initial catalog sync failed before backend recovery");
        }
        recover_backend();
        try {
            initialize_catalog_now();
        } catch (const std::exception& error) {
            // The supervisor stays available for the backend; service commands refresh the catalog again.
            log(50, "initial catalog lifecycle reconciliation failed", err_field(error.what()));
        }
        dispatcher->mark_catalog_ready();
        reaper->start();
        build_scheduler();
        scheduler->start();
        schedule_ready.store(true);
    }

    void open_database() {
        const std::string path = node_path::join(node_path::join(options.root_dir, "data"), "excubitor.sqlite");
        std::error_code ec;
        std::filesystem::create_directories(lapilli::fs::from_utf8(path).parent_path(), ec);
        database = std::make_unique<db::Database>(path, true);
        db::ensure_excubitor_schema(*database);
#ifdef __linux__
        if (!options.backend && !safe_mode()) local_keys::prepare(env,*database);
#endif
        daily_store = std::make_unique<daily::DailyStore>(*database);
        daily_store->clear_manual_updates();
    }

    void recover_backend() {
        // Hold the "excubitor" turn before requests are let in: a CLI start/restart then queues
        // behind the recovery instead of racing the adoption.
        std::promise<void> entered;
        auto entered_future = entered.get_future();
        const auto previous = state->excubitor_status();
        auto recovery = std::async(std::launch::async, [this, previous, &entered] {
            dispatcher->operations().run("excubitor", [&] {
                entered.set_value();
                return backend->recover(previous);
            });
        });
        entered_future.wait();
        dispatcher->mark_ready();
        try {
            recovery.get();
        } catch (const std::exception& error) {
            log(50, "initial Excubitor backend start failed; supervisor remains available", err_field(error.what()));
        }
        try {
            state->record_excubitor(backend->status());
        } catch (const std::exception& error) {
            log(50, "failed to persist recovered Excubitor backend status", err_field(error.what()));
        }
    }

    void close() {
        std::lock_guard guard(lifecycle);
        if (!started) return;
        if (summary_catalog) summary_catalog->expire();
        schedule_ready.store(false);
        dispatcher->begin_close();
        if (registry) registry->suspend_restarts();
        std::vector<std::string> errors;
        // No deployment or rollback may still write when the DB and the endpoint are released.
        if (scheduler) scheduler->close();
        if (reaper) {
            try {
                reaper->close();
            } catch (const std::exception& error) {
                errors.push_back(error.what());
            }
        }
        // Keep the endpoint and the DB while an accepted side effect may still write: a second
        // supervisor must not overlap the old operation.
        if (!dispatcher->drain_for(options.drain_timeout)) {
            throw std::runtime_error("local-control operations did not drain within " +
                                     std::to_string(options.drain_timeout.count()) + "ms");
        }
        server->close();
        started = false;
        try {
            backend->preserve_for_supervisor_shutdown();
        } catch (const std::exception& error) {
            errors.push_back(error.what());
        }
        try {
            state->record_excubitor(backend->status());
        } catch (const std::exception& error) {
            errors.push_back(error.what());
        }
        reset_owned();
        if (!errors.empty()) {
            std::string joined;
            for (const auto& error : errors) joined += (joined.empty() ? "" : "; ") + error;
            throw std::runtime_error("local-control supervisor cleanup failed: " + joined);
        }
    }

    /** Releases everything in the reverse order of its construction (the DB last). */
    void reset_owned() {
        if (summary_catalog) summary_catalog->expire();
        summary_catalog.reset();
        scheduler.reset();
        reaper.reset();
        server.reset();
        unit_operations.reset();
        unit_store.reset();
        executor.reset();
        catalog.reset();
        manager.reset();
        registry.reset();
        backend.reset();
        dispatcher.reset();
        daily_store.reset();
        database.reset();
    }
};

LocalControlSupervisor::LocalControlSupervisor(LocalControlSupervisorOptions options)
    : impl_(std::make_unique<Impl>(std::move(options))) {}

LocalControlSupervisor::~LocalControlSupervisor() {
    try {
        impl_->close();
    } catch (...) {
        // The destructor must not throw; close() reported the failure when it was called.
    }
}

std::shared_ptr<const memory::SummaryCatalog> LocalControlSupervisor::bind_summary_catalog() {
    std::lock_guard guard(impl_->lifecycle);
    if (impl_->started || impl_->summary_catalog) throw std::logic_error("summary already bound or started");
    const auto path = node_path::join(node_path::join(impl_->options.root_dir,"data"),"excubitor.sqlite");
    impl_->summary_catalog = std::make_shared<memory::SummaryCatalog>(path);
    return impl_->summary_catalog;
}

void LocalControlSupervisor::start() { impl_->start(); }

void LocalControlSupervisor::close() { impl_->close(); }

} // namespace excubitor::supervisor
