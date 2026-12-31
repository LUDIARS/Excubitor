// Domain: http-api
#include "backend/full_backend.hpp"

#include "backend/api_router.hpp"
#include "backend/build_version.hpp"
#include "backend/catalog_state.hpp"
#include "backend/hub_routes.hpp"
#include "backend/service_routes.hpp"
#include "backend/system_routes.hpp"
#include "common/node_path.hpp"
#include "common/static_files.hpp"
#include "daily/daily_scheduler.hpp"
#include "local_control/client.hpp"
#include "monitor/monitor.hpp"
#include "monitor/periodic.hpp"
#include "secrets/config_store.hpp"
#include "secrets/master_key.hpp"
#include "supervisor/catalog_runtime.hpp"

#include <charconv>
#include <chrono>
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
    CatalogState catalog;
    VersionState versions;
    ApiRouter router{router_options(options)};
    monitor::Monitor monitor{monitor_options()};
    /** publishExcubitorRuntimeVersion: what this process runs is read once; the checkout on disk may move on. */
    bool version_known = false;
    monitor::PeriodicTask version_watch{{[this] { read_version(); },
                                         [this] { return std::chrono::milliseconds(positive_env(*options.env, "EXCUBITOR_BUILD_VERSION_CACHE_MS", 60000)); },
                                         [this](const std::string& error) { log(40, "the build version could not be read", Json{{"err", error}}); }}};

    explicit Parts(FullBackendOptions given) : options(std::move(given)) {
        catalog.on_change([this](const CatalogPtr& next) { monitor.use_catalog(*next); });
        add_system_routes(router, options.boot, versions, catalog, *options.env);
        add_service_routes(router, monitor, catalog,
                           {.hostname = secrets::host_name(),
                            .now_ms = epoch_ms,
                            .function_metrics_timeout_ms = positive_env(*options.env, "EXCUBITOR_FUNCTION_METRICS_TIMEOUT_MS", 10000),
                            .last_log = {}});
        add_hub_routes(router, monitor.read_database(), [this] {
            const Json running = versions.runtime();
            return running.is_string() ? running.get<std::string>() : std::string();
        });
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
    }

    void stop() {
        monitor.stop();
        version_watch.stop();
    }
};

FullBackend::FullBackend(FullBackendOptions options) : parts_(std::make_unique<Parts>(std::move(options))) {}

FullBackend::~FullBackend() { stop(); }

void FullBackend::use_catalog(Json catalog) { parts_->use_catalog(std::move(catalog)); }

void FullBackend::start() { parts_->start(); }

void FullBackend::stop() { parts_->stop(); }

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
