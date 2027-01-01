// Domain: http-api
#include "backend/full_backend.hpp"

#include "backend/api_router.hpp"
#include "backend/build_version.hpp"
#include "backend/catalog_state.hpp"
#include "backend/chain_routes.hpp"
#include "backend/config_routes.hpp"
#include "backend/control_routes.hpp"
#include "backend/discovery.hpp"
#include "backend/federation_routes.hpp"
#include "backend/hub_routes.hpp"
#include "backend/launch_routes.hpp"
#include "backend/log_routes.hpp"
#include "backend/memory_routes.hpp"
#include "backend/service_routes.hpp"
#include "backend/site_operations_part.hpp"
#include "backend/system_routes.hpp"
#include "backend/vault_routes.hpp"
#include "catalog/root_catalog.hpp"
#include "catalog/roots.hpp"
#include "chain/service_entrance.hpp"
#include "chain/service_launch.hpp"
#include "common/node_path.hpp"
#include "common/static_files.hpp"
#include "daily/daily_scheduler.hpp"
#include "db/shared_database.hpp"
#include "federation/mesh_listener.hpp"
#include "federation/mesh_node.hpp"
#include "federation/mesh_policy.hpp"
#include "federation/mesh_service.hpp"
#include "local_control/client.hpp"
#include "local_control/service_adapter.hpp"
#include "log/log_service.hpp"
#include "memory/memory_monitor.hpp"
#include "monitor/monitor.hpp"
#include "monitor/periodic.hpp"
#include "process/breakaway.hpp"
#include "process/git_head.hpp"
#include "process/process_log.hpp"
#include "secrets/agent_token.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/config_store.hpp"
#include "secrets/master_key.hpp"
#include "secrets/settings.hpp"
#include "supervisor/catalog_runtime.hpp"
#include "supervisor/service_env.hpp"
#include "supervisor/vault_peer.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <iterator>
#include <utility>

namespace excubitor::backend {

using lapilli::Json;

namespace {

long long epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

ApiRouterOptions router_options(const FullBackendOptions& options) {
    ApiRouterOptions out;
    // No allowlist and no Access verifier: only this machine's own browser and programs reach these routes.
    out.log = [log = options.log](int level, const std::string& message, const Json& fields) { log("excubitor.http", level, message, fields); };
    out.new_id = [] { return local_control::random_uuid(); };
    out.now_ms = epoch_ms;
    out.slow_ms = positive_env(*options.env, "EXCUBITOR_SLOW_REQUEST_MS", 5000);
    return out;
}

/** getDiscordNotificationConfig(), read again each time (the settings page changes it); unreadable counts as unset. */
std::optional<daily::DiscordConfig> read_discord_config(const env::Reader& env) {
    try {
        secrets::MasterKeys keys(env);
        secrets::ConfigStore store(env, keys);
        return daily::discord_config(env.get("EXCUBITOR_DISCORD_WEBHOOK_URL"), store.value());
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

/** The supervisor; where this backend may not control services, only what asks how they are reaches it. */
local_control::Requester requester(bool control) {
    if (control) return {};
    return [](const local_control::RequestInput& input, const local_control::ClientOptions& options) {
        if (input.action != "status") throw std::runtime_error("service control is off: a safe boot, or not started by the supervisor");
        return local_control::request_local_control(input, options);
    };
}

} // namespace

long long positive_env(const env::Reader& env, const char* name, long long fallback) {
    const std::string text = env.get(name).value_or("");
    long long value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    return error == std::errc{} && end == text.data() + text.size() && value > 0 ? value : fallback;
}

/** In the order they depend on each other: what comes later may use what comes earlier, and goes first. */
struct FullBackend::Parts {
    FullBackendOptions options;
    std::string pages = node_path::join(options.root, "frontend/dist");
    /** The settings, the Vault and the peers are changed here. */
    bool edits_settings = options.control && options.edits_settings;
    /** What the checkout holds as this process starts. */
    const process::GitHead head = process::read_head(process::locate_git_checkout(options.root), options.root);
    CatalogState catalog;
    VersionState versions;
    ApiRouter router{router_options(options)};
    monitor::Monitor monitor{monitor_options()};
    memory::MemoryMonitor memory{memory_options()};
    /** Lines come in all the time: a connection of their own. */
    db::SharedDatabase log_db{options.db_path};
    log::LogService logs{log_options()};
    /** The other sites have a connection of their own: their questions come from the listener's threads. */
    db::SharedDatabase mesh_db{options.db_path};
    federation::MeshNode mesh_node{*options.env, mesh_db, options.log};
    supervisor::ServiceEnv service_env{*options.env, options.root, logger("excubitor.launch")};
    /** What changes services has a connection of its own, so a long write never holds the reading routes. */
    db::SharedDatabase control_db{options.db_path};
    local_control::ServiceAdapter control{requester(options.control)};
    secrets::Settings settings{*options.env, logger("excubitor.secrets")};
    vault::SharedVault vault{secrets::vault_dir(*options.env)};
    /** The chains of the screens and of the other services: all or none (options.control). */
    chain::HttpChains screens;
    std::unique_ptr<chain::ServiceEntrance> entrance = make_entrance();
    std::unique_ptr<chain::ServiceLaunch> launch =
        entrance ? std::make_unique<chain::ServiceLaunch>(entrance->chains(), entrance->lifecycle()) : nullptr;
    federation::MeshService mesh{mesh_options()};
    /** Made by start(), when the catalog (its default port) is known; nothing asks for it earlier. */
    std::unique_ptr<federation::MeshListener> mesh_listener;
    /** Only where services are controlled. */
    std::unique_ptr<SiteOperationsPart> operations;
    Discovery discovery{{&catalog, catalog::ars_root(*options.env, options.root), epoch_ms,
                         positive_env(*options.env, "EXCUBITOR_DISCOVERY_CACHE_MS", 30000), logger("excubitor.discovery")}};
    /** publishExcubitorRuntimeVersion: what this process runs is read once; the checkout on disk may move on. */
    bool version_known = false;
    monitor::PeriodicTask version_watch{{[this] { read_version(); },
                                         [this] { return std::chrono::milliseconds(positive_env(*options.env, "EXCUBITOR_BUILD_VERSION_CACHE_MS", 60000)); },
                                         [this](const std::string& error) { log(40, "the build version could not be read", Json{{"err", error}}); }}};

    explicit Parts(FullBackendOptions given) : options(std::move(given)) {
        catalog.on_change([this](const CatalogPtr& next) {
            monitor.use_catalog(*next);
            logs.use_catalog(*next);
            service_env.use_catalog(*next);
        });
        service_env.set_peers(
            [this](secrets::MasterKeys& keys, const std::string& id, const std::string& code) {
                db::Database own(options.db_path);
                return supervisor::fetch_peer_env(own, *options.env, keys, id, code);
            },
            mesh_node.vault_source());
        add_system_routes(router, options.boot, versions, catalog, *options.env);
        add_service_routes(router, monitor, catalog,
                           {.hostname = secrets::host_name(),
                            .now_ms = epoch_ms,
                            .function_metrics_timeout_ms = positive_env(*options.env, "EXCUBITOR_FUNCTION_METRICS_TIMEOUT_MS", 10000),
                            .last_log = [this](const std::string& code) { return last_log_view(logs.bus(), code); }});
        add_memory_routes(router, catalog, monitor.read_database(), epoch_ms);
        add_log_routes(router, {.logs = &logs,
                                .database = &log_db,
                                .now_ms = epoch_ms,
                                .new_id = [] { return local_control::random_uuid(); },
                                .llm_cache_ms = positive_env(*options.env, "EXCUBITOR_RECENT_LOG_CACHE_MS", 5000),
                                .log = logger("excubitor.log-query")});
        add_hub_routes(router, monitor.read_database(), [this] {
            const Json running = versions.runtime();
            return running.is_string() ? running.get<std::string>() : std::string();
        });
        if (entrance) add_chain_routes(router, screens);
        add_control_routes(router, {&catalog, &control, &control_db, [this] { monitor.sync_docker_soon(); }, logger("excubitor.control"),
                                    entrance ? &screens : nullptr, entrance ? &entrance->lifecycle() : nullptr});
        add_launch_routes(router, launch_deps());
        if (edits_settings) add_settings();
        add_mesh();
        if (entrance) add_operations();
        add_discovery_routes(router, discovery);
    }

    [[nodiscard]] std::function<void(int, const std::string&, const Json&)> logger(const char* name) const {
        return [log = options.log, name](int level, const std::string& message, const Json& fields) { log(name, level, message, fields); };
    }

    memory::MemoryMonitorOptions memory_options() {
        memory::MemoryMonitorOptions out;
        out.db_path = options.db_path;
        out.default_disks = {catalog::ars_root(*options.env, options.root), options.root};
        out.catalog = [this] { return catalog.get(); };
        out.processes = [this] { return monitor.processes().fresh(); };
        out.docker_stats = [this] { return monitor::sample_docker_stats(monitor.docker_endpoint()); };
        out.metrics = memory::fetch_metrics;
#ifdef _WIN32
        out.wsl = memory::run_wsl;
#endif
        out.now_ms = epoch_ms;
        out.new_id = [] { return local_control::random_uuid(); };
        out.log = options.log;
        return out;
    }

    log::LogServiceOptions log_options() {
        log::LogServiceOptions out;
        out.env = options.env;
        out.root = options.root;
        out.executable_dir = node_path::dirname(process::current_executable_path());
        process::ProcessLogConfig lines;
        lines.dir_env = options.env->get("EXCUBITOR_PROCESS_LOG_DIR");
        lines.cwd = options.root;
        out.process_log_dir = process::process_log_dir(lines);
        out.database = &log_db;
        out.catalog = [this] { return catalog.get(); };
        out.now_ms = epoch_ms;
        out.new_id = [] { return local_control::random_uuid(); };
        out.log = options.log;
        out.safe_mode = options.boot.log_safe;
        return out;
    }

    std::unique_ptr<chain::ServiceEntrance> make_entrance() {
        if (!options.control) return nullptr;
        chain::EntranceOptions entry;
        entry.link = std::move(options.service_link);
        entry.lock_path = node_path::join(node_path::dirname(options.db_path), "chains.lock");
        entry.catalog = options.linked_catalog ? options.linked_catalog : [this] { return catalog.get(); };
        entry.log = logger("excubitor.chain");
        entry.request = local_control::request_service_units;
        entry.screens = &screens;
        entry.more_operations = chain::launch_operations();
        std::ranges::move(SiteOperationsPart::chain_operations(), std::back_inserter(entry.more_operations));
        entry.goes_on = [this](const portus::ChainRecord& chain) { return SiteOperationsPart::goes_on(control_db, chain); };
        entry.done = [this] { monitor.sync_docker_soon(); };
        return std::make_unique<chain::ServiceEntrance>(control_db, std::move(entry));
    }

    void reload_catalog(const std::string& reason) {
        use_catalog(catalog::load_root_catalog(*options.env, options.root).catalog);
        log(30, "catalog reloaded", Json{{"reason", reason}});
    }

    void add_settings() {
        secrets::ensure_master_key(*options.env);
        settings.migrate_legacy();
        add_config_routes(router, {.settings = &settings,
                                   .reload_catalog = [this](const std::string& reason) { reload_catalog(reason); },
                                   .send_discord = [](const std::string& url, const std::string& content) {
                                       daily::send_discord_webhook(url, content, [](const auto& request) { return lapilli::http::fetch(request); });
                                   }});
        VaultRoutesDeps deps;
        deps.vault = &vault;
        deps.resolve = [this](const std::string& code) {
            const auto known = catalog.get();
            const Json* service = find_service(*known, code);
            return service_env.vault_values(service == nullptr ? Json{{"code", code}} : *service);
        };
        deps.peer_exists = [this](const std::string& id) { return mesh_node.peers().get(id).has_value(); };
        deps.master_secret = [this] { return secrets::MasterKeys(*options.env).current(); };
        const std::string agent_token = secrets::load_or_create_agent_token(*options.env, logger("excubitor.secrets.agent"));
        if (options.env->get("EXCUBITOR_SECRET_AGENT_LEGACY_TOKEN").value_or("") != "reject") deps.legacy_token = agent_token;
        deps.now_ms = epoch_ms;
        deps.log = options.log;
        add_vault_routes(router, deps);
    }

    federation::MeshServiceOptions mesh_options() {
        federation::MeshServiceOptions out;
        out.env = options.env;
        out.node = &mesh_node;
        out.database = &mesh_db;
        out.catalog = &catalog;
        out.vault = &vault;
        out.self.node = federation::local_node_name(*options.env);
        out.self.git_branch = head.branch;
        out.self.git_hash = head.hash;
        out.self.started_at = epoch_ms();
        // No Node.js here; a site that still shows the version gets a word it knows.
        out.self.platform = federation::platform_info(secrets::host_name(), "unknown");
        out.operations = [this](const federation::Caller& caller, const HttpRequest& request) {
            return operations ? operations->answer_peer(caller, request) : std::nullopt;
        };
        out.version = [this] {
            const Json running = versions.runtime();
            return running.is_string() ? running.get<std::string>() : std::string("unknown");
        };
        out.health = [this] { return monitor.health(); };
        out.alerts = [this] { return memory.resource_alerts()["alerts"]; };
        out.listener = [this] { return listener_status(); };
        out.discord = [this] { return read_discord_config(*options.env); };
        out.send = [](const std::string& url, const std::string& content) {
            daily::send_discord_webhook(url, content, [](const auto& request) { return lapilli::http::fetch(request); });
        };
        out.now_ms = epoch_ms;
        out.log = options.log;
        return out;
    }

    [[nodiscard]] federation::ListenerStatus listener_status() const { return mesh_listener ? mesh_listener->status() : federation::ListenerStatus{}; }

    federation::MeshListenerOptions listener_options() {
        federation::MeshListenerOptions out;
        out.env = options.env;
        out.default_port = federation::mesh_port_of(*catalog.get());
        out.handle = [this](const HttpRequest& request) {
            auto answer = mesh.peer_route(request);
            return answer ? std::move(*answer) : json_response(Json{{"error", "not_found"}}, 404);
        };
        out.body_limit = federation::MeshService::body_limit;
        out.body_bytes = federation::MeshService::max_body();
        out.log = logger("excubitor.federation.listener");
        return out;
    }

    void add_operations() {
        operations = std::make_unique<SiteOperationsPart>(SiteOperationsPartDeps{.root = options.root,
                                                                                .db_path = options.db_path,
                                                                                .env = options.env,
                                                                                .catalog = &catalog,
                                                                                .control = &control,
                                                                                .mesh_node = &mesh_node,
                                                                                .mesh = &mesh,
                                                                                .entrance = entrance.get(),
                                                                                .screens = &screens,
                                                                                .boot_hash = head.hash,
                                                                                .log = options.log});
        operations->add_routes(router);
    }

    void add_mesh() {
        if (edits_settings) {
            (void)mesh_node.mesh_token();
            const auto sealed = mesh_node.peers().reseal_legacy();
            if (sealed.resealed + sealed.failed > 0) {
                log(30, "peer secrets resealed with the stored master key", Json{{"resealed", sealed.resealed}, {"failed", sealed.failed}});
            }
        }
        add_federation_routes(router, {.env = options.env,
                                       .mesh = &mesh,
                                       .peers = &mesh_node.peers(),
                                       .database = &mesh_db,
                                       .catalog = &catalog,
                                       .node = federation::local_node_name(*options.env),
                                       .listener = [this] { return listener_status(); },
                                       .may_write = edits_settings,
                                       .new_id = [] { return local_control::random_uuid(); },
                                       .now_ms = epoch_ms,
                                       .log = logger("excubitor.federation")});
        if (const Json auth = federation::describe_mesh_auth(*options.env); auth["warning"].is_string()) {
            log(40, auth["warning"].get<std::string>(), Json{{"mesh_auth", auth}});
        }
    }

    LaunchRoutesDeps launch_deps() {
        LaunchRoutesDeps out;
        out.catalog = &catalog;
        out.control = &control;
        out.database = &control_db;
        out.downtime = &monitor.downtime();
        out.service_env = &service_env;
        out.fragments = [this] {
            catalog::FragmentContext context;
            context.env = options.env;
            context.cwd = options.root;
            context.ars_root = catalog::ars_root(*options.env, options.root);
            return context;
        };
        out.reload_catalog = [this](const std::string& reason) { reload_catalog(reason); };
        out.now_ms = epoch_ms;
        out.log = logger("excubitor.launch");
        out.chains = entrance ? &screens : nullptr;
        out.launch = launch.get();
        return out;
    }

    void log(int level, const std::string& message, const Json& fields) const { options.log("excubitor.backend", level, message, fields); }

    monitor::MonitorOptions monitor_options() {
        monitor::MonitorOptions out;
        out.db_path = options.db_path;
        out.root = options.root;
        out.hostname = secrets::host_name();
        out.env = options.env;
        out.catalog = [this] { return catalog.get(); };
        out.now_ms = epoch_ms;
        out.new_id = [] { return local_control::random_uuid(); };
        out.excubitor_disk_version = [this](const Json& current) {
            return runtime_version_of(resolve_build_version(current, "excubitor", options.root, *options.env));
        };
        out.discord = [this] { return read_discord_config(*options.env); };
        out.checked = options.on_monitor_round;
        out.log = options.log;
        out.port_report_ms = positive_env(*options.env, "EXCUBITOR_PORT_REPORT_CACHE_MS", 5000);
        return out;
    }

    void read_version() {
        const Json build = resolve_build_version(*catalog.get(), "excubitor", options.root, *options.env);
        versions.set_build(build);
        if (version_known) return;
        version_known = true;
        const std::string version = options.boot.version == "unknown" ? runtime_version_of(build) : options.boot.version;
        versions.set_runtime(version);
        if (options.on_version) options.on_version(version);
        log(30, "Excubitor runtime version published",
            Json{{"version", version},
                 {"versionSource", build.is_object() ? build["patch_source"] : Json("unversioned")},
                 {"gitHash", build.is_object() ? build["git_hash"] : Json(nullptr)}});
    }

    /** syncCatalog: the services rows that the monitor writes to. */
    void use_catalog(Json next) {
        {
            db::Database database(options.db_path);
            (void)supervisor::sync_catalog(database, next, [] { return local_control::random_uuid(); });
        }
        catalog.set(std::move(next));
    }

    void start() {
        version_watch.start();
        monitor.start();
        memory.start();
        logs.start();
        discovery.start();
        // The other sites are let in where EXCUBITOR_FEDERATION_LISTEN names an address, and never by a safe boot.
        if (options.control) mesh_listener = std::make_unique<federation::MeshListener>(listener_options());
        mesh.start();
        if (operations) operations->start();
        if (mesh_listener) mesh_listener->start();
    }

    bool stop() {
        if (mesh_listener) mesh_listener->stop();
        const bool ended = !operations || operations->stop(std::chrono::seconds(3));
        if (entrance) entrance->stop();
        mesh.stop();
        discovery.stop();
        logs.stop();
        memory.stop();
        monitor.stop();
        version_watch.stop();
        return ended;
    }
};

FullBackend::FullBackend(FullBackendOptions options) : parts_(std::make_unique<Parts>(std::move(options))) {}

FullBackend::~FullBackend() { (void)stop(); }

void FullBackend::use_catalog(Json catalog) { parts_->use_catalog(std::move(catalog)); }

void FullBackend::start() { parts_->start(); }

bool FullBackend::stop() { return parts_->stop(); }

std::optional<LocalResponse> FullBackend::answer(const HttpRequest& request) const {
    auto answer = parts_->router.handle(request);
    if (answer || (request.method != "GET" && request.method != "HEAD")) return answer;
    auto file = read_static_file(parts_->pages, request.path);
    if (!file) return std::nullopt;
    LocalResponse page;
    page.content_type = std::move(file->content_type);
    page.body = std::move(file->body);
    // The page is a program of its own: the policy of the plain pages (no scripts) would leave it blank.
    page.headers = {{"Cache-Control", "no-cache"}, {"Content-Security-Policy", "object-src 'none'; base-uri 'self'"}};
    return page;
}

bool FullBackend::takes(const std::string& method, const std::string& path) const {
    if (parts_->router.takes(method, path)) return true;
    return (method == "GET" || method == "HEAD") && (path == "/" || path == "/index.html") && read_static_file(parts_->pages, "/index.html");
}

} // namespace excubitor::backend
