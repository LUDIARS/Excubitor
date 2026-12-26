// Domain: http-api
// excubitor-backend: the Excubitor backend on 17332 (src/server.ts), stage 4a.
//
//   excubitor-backend [--service] [--safe] [--no-logs] [--node=<path>]
//       runs in the current directory (the Excubitor checkout). Listens on EXCUBITOR_PORT (17332),
//       starts the Node backend (dist/server.js, the mode flags passed on) on a free loopback port given
//       as EXCUBITOR_LISTEN_PORT, and relays every request it does not answer itself (backend/http_relay).
//       /health is this process's own answer (backend/health_cache): version, pid, token, boot modes and
//       start time are its own, and a background poll of the Node child only decides readiness. Node is `--node`, else EXCUBITOR_NODE_PATH, else `node` on PATH.
//
// Stage 5a-1: before Node starts, this process applies every table of data/excubitor.sqlite
// (db/excubitor_schema) and then runs the liveness_history retention sweep (backend/retention_loop).
// Stage 5a-2: this process watches the catalog files (backend/catalog_watch), reads the catalog with
// a last-known-good cache and tells the Node child to reload over its internal port
// (POST /api/v1/internal/native/catalog-reload with this boot's EXCUBITOR_NATIVE_TOKEN). That path is
// not relayed from 17332.
// Stage 5b: the monitor (monitor/monitor) checks the services, writes their states and answers the
// reading routes about them (backend/service_routes); Node gets the process list and the health results
// over its internal port.
// Stage 5c: what changes services (backend/control_routes, launch_routes, update_routes) and the scan for
// new repositories (backend/discovery) are answered here; the supervisor does the starting and stopping.
// Stage 5d: the logs (log/log_service, backend/log_routes): the lines of every service, the error rules, the
// search in past logs and the daily packing into Parquet.
// Stage 5e: the memory and CPU of the services, WSL and this machine (memory/memory_monitor).
// Stage 5f: config.enc (secrets/settings, backend/config_routes), the Vault and the secret-agent
// (vault/vault, backend/vault_routes). This process makes the master key and the agent token before Node starts.
// Stage 5g: the other nodes (federation/mesh_service, mesh_listener, backend/federation_routes): the listener for
// them on 17335, their health, this node's answer to them, the overview, and the Vault values of a site PC.
// Stage 5g-2: what this node or another asks to be done (operations/runner, execute, backend/operation_routes):
// updates, restarts and first installs, one at a time; the end of an update of Excubitor itself.
// Stage 5h: what guards this machine (backend/guards): the traffic watch, the blocks, the DNS filter, the Cloudflare broker,
// the public entrance and its record, the security reports. An entrance that is set up but cannot start ends this process.
// Stage 6c: Claude Code on an error task (auto_fix/repair_runner, backend/auto_fix_routes) and the crashes of Anatomia handed
// to Concordia (auto_fix/concordia_dispatch).
// Stage 6d: the computing jobs on AWS (aws_compute/worker, backend/aws_compute_routes).
// Stage 6e: the Colab job of this site, for the head office (colab/runner, backend/colab_routes).
// Stage 6f: the databases this PC runs itself (local_postgres, garnet, test_clusters, pg_backup, backend/cluster_routes).
// Stage 6g: the distributions of releases/*.yaml (release, backend/release_routes).
// Stage 5a-4: the routes C++ answers (backend/api_router) sit behind the same browser guard as Node's.
// The Node child gets EXCUBITOR_NATIVE_OWNS naming what it must leave to this process.
//
// The Node child dies with this process (backend/node_child). When it exits, this process exits with
// its code, so the supervisor's restart policy covers both. Ctrl+C / Ctrl+Break / console close
// (SIGINT / SIGTERM elsewhere) end the child and exit 0. Listen failure: exit 1 before Node starts.
#include "auto_fix/concordia_dispatch.hpp"
#include "auto_fix/repair_runner.hpp"
#include "aws_compute/job_chains.hpp"
#include "backend/api_router.hpp"
#include "backend/auto_fix_routes.hpp"
#include "backend/aws_compute_routes.hpp"
#include "backend/cluster_routes.hpp"
#include "backend/release_routes.hpp"
#include "backend/colab_routes.hpp"
#include "backend/boot_mode.hpp"
#include "backend/build_version.hpp"
#include "backend/catalog_state.hpp"
#include "backend/chain_routes.hpp"
#include "backend/catalog_watch.hpp"
#include "backend/config_routes.hpp"
#include "backend/control_routes.hpp"
#include "backend/discovery.hpp"
#include "backend/federation_routes.hpp"
#include "backend/guards.hpp"
#include "backend/health_cache.hpp"
#include "backend/http_relay.hpp"
#include "backend/hub_routes.hpp"
#include "backend/launch_routes.hpp"
#include "backend/log_routes.hpp"
#include "backend/mcp_routes.hpp"
#include "backend/memory_routes.hpp"
#include "backend/native_owned.hpp"
#include "backend/node_child.hpp"
#include "backend/operation_routes.hpp"
#include "backend/retention_loop.hpp"
#include "backend/review_routes.hpp"
#include "backend/service_routes.hpp"
#include "backend/system_routes.hpp"
#include "backend/terminal_routes.hpp"
#include "backend/update_routes.hpp"
#include "backend/vault_routes.hpp"
#include "catalog/root_catalog.hpp"
#include "catalog/roots.hpp"
#include "chain/service_executions.hpp"
#include "chain/service_node.hpp"
#include "common/env.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/number_text.hpp"
#include "common/static_files.hpp"
#include "db/excubitor_schema.hpp"
#include "db/retention.hpp"
#include "db/sqlite.hpp"
#include "daily/daily_scheduler.hpp"
#include "federation/mesh_listener.hpp"
#include "federation/mesh_node.hpp"
#include "federation/mesh_policy.hpp"
#include "federation/mesh_service.hpp"
#include "local_control/client.hpp"
#include "local_control/service_adapter.hpp"
#include "log/log_service.hpp"
#include "mcp/mcp_json.hpp"
#include "memory/memory_monitor.hpp"
#include "monitor/monitor.hpp"
#include "operations/execute.hpp"
#include "operations/peer_operations.hpp"
#include "operations/self_recovery.hpp"
#include "operations/site_operations.hpp"
#include "operations/site_sources.hpp"
#include "process/breakaway.hpp"
#include "process/git_head.hpp"
#include "process/process_log.hpp"
#include "process/topology.hpp"
#include "revisor_build/dispatch_chains.hpp"
#include "revisor_build/executor.hpp"
#include "revisor_build/site_builds.hpp"
#include "secrets/agent_token.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/master_key.hpp"
#include "secrets/service_agent_token.hpp"
#include "secrets/settings.hpp"
#include "security/browser_allowlist.hpp"
#include "security/cf_access_jwt.hpp"
#include "supervisor/catalog_runtime.hpp"
#include "supervisor/launch.hpp"
#include "supervisor/loopback_http.hpp"
#include "supervisor/service_env.hpp"
#include "terminal/credentials.hpp"
#include "viewer/manifest.hpp"
#include "update/checkout.hpp"
#include "update/steps.hpp"
#include "vault/secret_chains.hpp"
#include "vault/vault.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/http/server.hpp>
#include <lapilli/json.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <unistd.h>
#endif

namespace {

namespace be = excubitor::backend;
using lapilli::Json;

std::atomic<bool> g_stopping{false};
be::NodeChild* g_child = nullptr;

long long current_pid() {
#ifdef _WIN32
    return static_cast<long long>(GetCurrentProcessId());
#else
    return static_cast<long long>(::getpid());
#endif
}

void request_stop() {
    g_stopping = true;
    if (g_child != nullptr) g_child->terminate();
}

#ifdef _WIN32
BOOL WINAPI on_console_event(DWORD event) {
    switch (event) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            request_stop();
            return TRUE;
        default:
            return FALSE;
    }
}
#else
void on_signal(int) { request_stop(); }
#endif

long long epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

/** One pino-shaped line on stdout (data/process-logs/excubitor.out.log under the supervisor). */
void log_named(const char* name, int level, const std::string& message, const Json& fields) {
    Json line = Json::object();
    line["level"] = level;
    line["time"] = epoch_ms();
    line["name"] = name;
    line["pid"] = current_pid();
    for (auto it = fields.begin(); it != fields.end(); ++it) line[it.key()] = it.value();
    line["msg"] = message;
    const std::string text = lapilli::json::stringify(line) + "\n";
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
}

void log_line(int level, const std::string& message, const Json& fields = Json::object()) {
    log_named("excubitor.backend", level, message, fields);
}

/** log_named for the parts that name their logger themselves. */
void log_by_name(const std::string& logger, int level, const std::string& message, const Json& fields) {
    log_named(logger.c_str(), level, message, fields);
}

/** readPositiveIntEnv(name, fallback) for a decimal value. */
long long positive_env(const char* name, long long fallback) {
    const std::string text = excubitor::env::get(name).value_or("");
    if (text.empty() || text.size() > 15 || text.find_first_not_of("0123456789") != std::string::npos) return fallback;
    const long long value = excubitor::require_integer<long long>(text);
    return value > 0 ? value : fallback;
}

/** readAdminAccessConfig(): runtime-config `cloudflareAccess` of excubitor; unreadable counts as unset. */
std::optional<excubitor::security::AccessJwtConfig> read_access_config(excubitor::secrets::Settings& settings) {
    try {
        const auto runtime = settings.runtime_config("excubitor");
        if (!runtime || !runtime->contains("cloudflareAccess")) return std::nullopt;
        return excubitor::security::parse_access_jwt_config((*runtime)["cloudflareAccess"]);
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

/** Runtime-config `serviceLink` of excubitor: how other services reach it (spec/feature/service-chain.md). */
excubitor::chain::ServiceLink::Read read_link_config(excubitor::secrets::Settings& settings) {
    try {
        return excubitor::chain::read_service_link(settings.runtime_config("excubitor"));
    } catch (const std::exception& error) {
        return {std::nullopt, error.what()};
    }
}

/** readBrowserAllowlist(): the administrator's origins, without the public ones when Access is not set up. */
excubitor::security::BrowserAllowlist read_browser_allowlist(bool access_configured) {
    namespace sec = excubitor::security;
    const auto log = [](int level, const std::string& message, const Json& fields) {
        log_named("excubitor.security.browser", level, message, fields);
    };
    const std::string name = sec::kBrowserAllowlistEnv;
    auto parsed = sec::parse_browser_allowlist(excubitor::env::get(name).value_or(""));
    if (!parsed.invalid.empty()) log(40, name + " has invalid entries; they are ignored", Json{{"invalid", parsed.invalid}});
    if (!parsed.allowlist.access_hosts.empty() && !access_configured) {
        log(50, name + " lists public hosts but Cloudflare Access (runtime-config cloudflareAccess of excubitor) is not configured; they are disabled",
            Json{{"hosts", parsed.allowlist.access_hosts}});
        parsed.allowlist = sec::without_public_origins(parsed.allowlist);
    }
    return parsed.allowlist;
}

/** getDiscordNotificationConfig(), read again each time (the settings page changes it); unreadable counts as unset. */
std::optional<excubitor::daily::DiscordConfig> read_discord_config(excubitor::secrets::Settings& settings) {
    try {
        return excubitor::daily::discord_config(excubitor::env::get("EXCUBITOR_DISCORD_WEBHOOK_URL"), settings.read());
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

/** What this node tells the others about the running Excubitor: the commit it started from, not a later one on disk. */
excubitor::federation::SelfInfo self_info(const Json& catalog, const std::string& root, const std::string& node) {
    excubitor::federation::SelfInfo self;
    self.node = excubitor::federation::local_node_name(excubitor::env::process_reader());
    const Json* own = be::find_service(catalog, "excubitor");
    const std::string dir = own == nullptr ? root : excubitor::fields::text(*own, "cwd").value_or(root);
    const auto head = excubitor::process::read_head(excubitor::process::locate_git_checkout(dir), dir);
    self.git_branch = head.branch;
    self.git_hash = head.hash;
    self.started_at = epoch_ms();
    lapilli::process::Spec ask;
    ask.argv = {node, "--version"};
    ask.timeout = std::chrono::seconds(10);
    const auto version = lapilli::process::run(ask);
    const std::string text = lapilli::text::js_trim(version.out);
    self.platform = excubitor::federation::platform_info(excubitor::secrets::host_name(), text.empty() ? "unknown" : text);
    return self;
}

struct Args {
    /** --service / --safe / --no-logs, as given (they go to the Node child too). */
    std::vector<std::string> modes;
    std::string node;
};

bool parse_args(int argc, char** argv, Args& args) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--service" || arg == "--safe" || arg == "--no-logs") args.modes.push_back(arg);
        else if (arg.rfind("--node=", 0) == 0) args.node = arg.substr(7);
        else {
            std::fprintf(stderr, "[excubitor-backend] unknown argument: %s\n", arg.c_str());
            return false;
        }
    }
    return true;
}

/** The everyday backend's port. */
constexpr int kDefaultPort = 17332;

} // namespace

int main(int argc, char** argv) {
    Args args;
    if (!parse_args(argc, argv, args)) return 2;
    const std::string root = lapilli::fs::to_utf8(std::filesystem::current_path());

    int port = 0;
    try {
        port = lapilli::http::resolve_port(excubitor::env::get("EXCUBITOR_PORT"), kDefaultPort, "EXCUBITOR_PORT");
    } catch (const std::exception& error) {
        log_line(50, error.what());
        return 1;
    }
    std::string node = args.node;
    if (node.empty()) node = excubitor::env::get("EXCUBITOR_NODE_PATH").value_or("");
    // The supervisor passes a bare name where there are no shims to resolve (not Windows), and the child is started by path.
    if (node.empty() || node == "node") node = lapilli::process::find_executable("node").value_or("");
    if (node.empty()) {
        log_line(50, "node was not found on PATH (set EXCUBITOR_NODE_PATH)");
        return 1;
    }

    const be::BootMode mode = be::detect_boot_mode(excubitor::env::process_reader(), args.modes);
    be::HealthCache health({current_pid(), excubitor::env::get("EXCUBITOR_INSTANCE_TOKEN"), mode, excubitor::process::iso_now(), excubitor::env::get("EXCUBITOR_INSTANCE_PROOF") == "sha256"},
                           excubitor::process::iso_now);
    be::CatalogState catalog_state;
    be::VersionState versions;
    // The keys come first: Node reads them when it starts, and never has to make one of its own.
    try {
        excubitor::secrets::ensure_master_key(excubitor::env::process_reader());
    } catch (const std::exception& error) {
        log_named("excubitor.config", 50, "the master key cannot be used; config.enc stays as it is", Json{{"err", error.what()}});
    }
    excubitor::secrets::Settings settings(excubitor::env::process_reader(), [](int level, const std::string& message, const Json& fields) {
        log_named("excubitor.config", level, message, fields);
    });
    settings.migrate_legacy();
    const std::string agent_token = excubitor::secrets::load_or_create_agent_token(
        excubitor::env::process_reader(), [](int level, const std::string& message, const Json& fields) {
            log_named("excubitor.secrets.agent-token", level, message, fields);
        });
    const auto access_config = read_access_config(settings);
    be::ApiRouterOptions router_options;
    router_options.allowlist = read_browser_allowlist(access_config.has_value());
    if (access_config) {
        auto verifier = std::make_shared<excubitor::security::AdminAccessVerifier>(*access_config);
        router_options.verify_access = [verifier](const std::string& token) { return verifier->verify(token); };
    }
    router_options.log = [](int level, const std::string& message, const Json& fields) {
        log_named("excubitor.http", level, message, fields);
    };
    router_options.new_id = [] { return excubitor::local_control::random_uuid(); };
    router_options.now_ms = epoch_ms;
    router_options.slow_ms = positive_env("EXCUBITOR_SLOW_REQUEST_MS", 5000);
    be::ApiRouter router(router_options);
    be::add_system_routes(router, mode, versions, catalog_state, excubitor::env::process_reader());

    std::atomic<std::uint16_t> upstream{0};
    be::RelayOptions options;
    options.port = static_cast<std::uint16_t>(port);
    options.upstream_port = [&upstream] { return upstream.load(); };
    const std::string pages = excubitor::node_path::join(root, "frontend/dist");
    options.local = [&health, &router, &pages](const be::LocalRequest& request) -> std::optional<be::LocalResponse> {
        if (request.path.rfind(be::kNativeInternalPrefix, 0) == 0) {
            be::LocalResponse response;
            response.status = 404;
            response.body = R"({"error":"not_found"})";
            return response;
        }
        const bool liveness = request.path == "/api/health";
        if ((request.path != "/health" && !liveness) || (request.method != "GET" && request.method != "HEAD")) {
            auto answer = router.handle(request);
            if (answer || (request.method != "GET" && request.method != "HEAD")) return answer;
            // The built page. A path without a file may be a route that Node still has.
            auto file = excubitor::read_static_file(pages, request.path);
            if (!file) return std::nullopt;
            be::LocalResponse page;
            page.content_type = std::move(file->content_type);
            page.body = std::move(file->body);
            page.headers = {{"Cache-Control", "no-cache"}};
            return page;
        }
        const auto answer = liveness ? health.liveness() : health.answer();
        be::LocalResponse response;
        response.status = answer.status;
        response.body = answer.body;
        return response;
    };
    be::RelayServer relay(options);
    try {
        relay.listen();
    } catch (const std::exception& error) {
        log_line(50, "Excubitor server listen error", Json{{"err", error.what()}, {"port", port}});
        return 1;
    }

#ifdef _WIN32
    SetConsoleCtrlHandler(on_console_event, TRUE);
#else
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#endif

    // Node's openDb: create data/, apply the schema. A failure ends the boot like Node's does.
    std::unique_ptr<excubitor::db::Database> retention_db;
    std::string db_path;
    try {
        const auto data_dir = std::filesystem::path(lapilli::fs::from_utf8(root)) / "data";
        std::filesystem::create_directories(data_dir);
        db_path = lapilli::fs::to_utf8(data_dir / "excubitor.sqlite");
        {
            excubitor::db::Database database(db_path, true);
            excubitor::db::ensure_excubitor_schema(database);
        }
        retention_db = std::make_unique<excubitor::db::Database>(db_path);
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }
    be::RetentionLoop retention({
        [&root] {
            return excubitor::db::retention_config_of(
                excubitor::catalog::load_root_catalog(excubitor::env::process_reader(), root).catalog);
        },
        [&retention_db](const excubitor::db::RetentionConfig& config) {
            const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::system_clock::now().time_since_epoch()).count();
            return excubitor::db::sweep_retention_once(*retention_db, config, now);
        },
        [](int level, const std::string& message, const std::string& detail) {
            Json fields = Json::object();
            if (level >= 40) fields["err"] = detail;
            else fields["liveness_deleted"] = excubitor::require_integer<long long>(detail);
            log_line(level, message, fields);
        },
    });

    excubitor::supervisor::ServiceEnv service_env(excubitor::env::process_reader(), root, [](int level, const std::string& message, const Json& fields) {
        log_named("excubitor.process.inject", level, message, fields);
    });

    // Reads the catalog for the routes and loops here. Throws like load_root_catalog.
    excubitor::catalog::FragmentCache fragment_cache;
    std::mutex catalog_mutex;
    const auto read_catalog = [&] {
        std::lock_guard reading(catalog_mutex);
        auto loaded = excubitor::catalog::load_root_catalog(excubitor::env::process_reader(), root, &fragment_cache);
        for (const auto& warning : loaded.warnings) log_line(40, warning);
        std::vector<std::string> topology_warnings;
        (void)excubitor::process::topology_from_catalog(loaded.catalog, excubitor::env::process_reader(), topology_warnings);
        for (const auto& warning : topology_warnings) log_line(40, warning);
        {
            // syncCatalog: the services rows the monitor writes to.
            excubitor::db::Database database(db_path);
            (void)excubitor::supervisor::sync_catalog(database, loaded.catalog, [] { return excubitor::local_control::random_uuid(); });
        }
        service_env.use_catalog(loaded.catalog);
        catalog_state.set(std::move(loaded.catalog));
    };
    try {
        read_catalog();
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }

    namespace mon = excubitor::monitor;
    std::atomic<std::uint16_t> internal_port{0};
    const std::string native_token = lapilli::crypto::random_hex(32);
    const auto push_to_node = [&](const std::string& name, const Json& document) {
        const int port_now = internal_port.load();
        if (port_now == 0) return;
        (void)excubitor::supervisor::loopback_request(
            port_now, "POST", std::string(be::kNativeInternalPrefix) + name,
            {{"x-excubitor-native-token", native_token}, {"Content-Type", "application/json"}}, std::chrono::seconds(10), nullptr,
            1u << 20, lapilli::json::stringify(document));
    };
    std::unique_ptr<mon::Monitor> monitor;
    try {
        mon::MonitorOptions monitor_options;
        monitor_options.db_path = db_path;
        monitor_options.root = root;
        monitor_options.hostname = excubitor::secrets::host_name();
        monitor_options.env = &excubitor::env::process_reader();
        monitor_options.catalog = [&catalog_state] { return catalog_state.get(); };
        monitor_options.now_ms = epoch_ms;
        monitor_options.new_id = [] { return excubitor::local_control::random_uuid(); };
        monitor_options.excubitor_disk_version = [&root](const Json& catalog) {
            return be::runtime_version_of(be::resolve_build_version(catalog, "excubitor", root, excubitor::env::process_reader()));
        };
        monitor_options.discord = [&settings] { return read_discord_config(settings); };
        monitor_options.push = [&](const std::string& name, const Json& document) {
            if (name == "health") health.set_monitor_checked_at(excubitor::process::iso_now());
            push_to_node(name, document);
        };
        monitor_options.log = [](const std::string& logger, int level, const std::string& message, const Json& fields) {
            log_named(logger.c_str(), level, message, fields);
        };
        monitor_options.port_report_ms = positive_env("EXCUBITOR_PORT_REPORT_CACHE_MS", 5000);
        monitor = std::make_unique<mon::Monitor>(std::move(monitor_options));
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }
    catalog_state.on_change([&monitor](const be::CatalogPtr& catalog) { monitor->use_catalog(*catalog); });

    namespace mem = excubitor::memory;
    std::unique_ptr<mem::MemoryMonitor> memory;
    try {
        mem::MemoryMonitorOptions memory_options;
        memory_options.db_path = db_path;
        memory_options.default_disks = {excubitor::catalog::ars_root(excubitor::env::process_reader(), root), root};
        memory_options.catalog = [&catalog_state] { return catalog_state.get(); };
        memory_options.processes = [&monitor] { return monitor->processes().fresh(); };
        memory_options.docker_stats = [&monitor] { return mon::sample_docker_stats(monitor->docker_endpoint()); };
        memory_options.metrics = mem::fetch_metrics;
#ifdef _WIN32
        memory_options.wsl = mem::run_wsl;
#endif
        memory_options.now_ms = epoch_ms;
        memory_options.new_id = [] { return excubitor::local_control::random_uuid(); };
        memory_options.push = [&push_to_node](const Json& document) { push_to_node("resource-alerts", document); };
        memory_options.log = [](const std::string& logger, int level, const std::string& message, const Json& fields) {
            log_named(logger.c_str(), level, message, fields);
        };
        memory = std::make_unique<mem::MemoryMonitor>(std::move(memory_options));
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }
    be::add_memory_routes(router, catalog_state, monitor->read_database(), epoch_ms);

    // The logs: their own connection, since a burst of error lines writes a row for each.
    std::unique_ptr<excubitor::db::SharedDatabase> log_db;
    try {
        log_db = std::make_unique<excubitor::db::SharedDatabase>(db_path);
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }
    excubitor::log::LogServiceOptions log_options;
    log_options.env = &excubitor::env::process_reader();
    log_options.root = root;
    log_options.executable_dir = excubitor::node_path::dirname(excubitor::process::current_executable_path());
    excubitor::process::ProcessLogConfig process_logs;
    process_logs.dir_env = excubitor::env::get("EXCUBITOR_PROCESS_LOG_DIR");
    process_logs.cwd = root;
    log_options.process_log_dir = excubitor::process::process_log_dir(process_logs);
    log_options.database = log_db.get();
    log_options.catalog = [&catalog_state] { return catalog_state.get(); };
    log_options.now_ms = epoch_ms;
    log_options.new_id = [] { return excubitor::local_control::random_uuid(); };
    log_options.log = [](const std::string& logger, int level, const std::string& message, const Json& fields) {
        log_named(logger.c_str(), level, message, fields);
    };
    log_options.safe_mode = mode.log_safe;
    excubitor::log::LogService logs(std::move(log_options));
    logs.use_catalog(*catalog_state.get());
    catalog_state.on_change([&logs](const be::CatalogPtr& catalog) { logs.use_catalog(*catalog); });
    be::LogRoutesDeps log_deps;
    log_deps.logs = &logs;
    log_deps.database = log_db.get();
    log_deps.now_ms = epoch_ms;
    log_deps.new_id = [] { return excubitor::local_control::random_uuid(); };
    log_deps.llm_cache_ms = positive_env("EXCUBITOR_RECENT_LOG_CACHE_MS", 5000);
    log_deps.log = [](int level, const std::string& message, const Json& fields) { log_named("excubitor.log-query", level, message, fields); };
    be::add_log_routes(router, log_deps);
    be::add_service_routes(router, *monitor, catalog_state,
                           {excubitor::secrets::host_name(), epoch_ms, positive_env("EXCUBITOR_FUNCTION_METRICS_TIMEOUT_MS", 10000),
                            [&logs](const std::string& code) { return be::last_log_view(logs.bus(), code); }});

    // Reads the catalog here and has the Node backend read it too. The error when it cannot be read here.
    const auto reload_catalog = [&](const std::string& reason) {
        std::string failed;
        try {
            read_catalog();
            log_line(30, "catalog reloaded", Json{{"reason", reason}, {"services", (*catalog_state.get())["services"].size()}});
        } catch (const std::exception& error) {
            failed = error.what();
            log_line(40, "catalog read failed; the last catalog stays", Json{{"err", failed}});
        }
        excubitor::supervisor::LoopbackFailure failure;
        const auto response = excubitor::supervisor::loopback_request(
            internal_port.load(), "POST", std::string(be::kNativeInternalPrefix) + "catalog-reload",
            {{"x-excubitor-native-token", native_token}, {"Content-Type", "application/json"}}, std::chrono::seconds(60), &failure);
        if (!response || !response->ok()) {
            log_line(40, "catalog reload request to the Node backend failed",
                     Json{{"err", response ? "HTTP " + std::to_string(response->status) : failure.message}});
        }
        return failed;
    };

    // What changes services: their own connection, so a long update never holds the reading routes.
    const excubitor::local_control::ServiceAdapter control;
    std::unique_ptr<excubitor::db::SharedDatabase> control_db;
    try {
        control_db = std::make_unique<excubitor::db::SharedDatabase>(db_path);
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }
    const auto log_to = [](const char* name) {
        return [name](int level, const std::string& message, const Json& fields) { log_named(name, level, message, fields); };
    };
    // The chains the screens and the other services start: kept in the database, so they are known after a restart too.
    excubitor::chain::HttpChains http_chains;
    std::unique_ptr<excubitor::chain::ChainLedger> chain_ledger;
    std::unique_ptr<excubitor::chain::ExecutionStore> executions;
    excubitor::chain::NodeChains node_chains(
        [&](const portus::ChainKey& key, portus::ChainEnvelope& envelope, const portus::ChainUnit* root) {
            // The other operations' data is what the chain itself holds.
            if (executions->of_chain(key)) excubitor::chain::ServiceExecutions::dress(*executions, *chain_ledger, epoch_ms(), key, envelope, root);
        },
        log_to("excubitor.chain"));
    excubitor::chain::LedgerLock chain_lock(lapilli::fs::to_utf8(lapilli::fs::from_utf8(db_path).parent_path() / "chains.lock"));
    /** There before the first chain comes in; only its chains can be cancelled. */
    std::unique_ptr<excubitor::colab::PeerChains> colab_chains;
    std::unique_ptr<excubitor::chain::ServiceChains> chains;
    try {
        chain_ledger = std::make_unique<excubitor::chain::ChainLedger>(*control_db);
        executions = std::make_unique<excubitor::chain::ExecutionStore>(*control_db);
        excubitor::chain::ServiceChainsDeps chain_deps;
        chain_deps.ledger = chain_ledger.get();
        chain_deps.lock = &chain_lock;
        chain_deps.send = [&http_chains, &node_chains](const portus::ChainOutgoing& frame) {
            if (!node_chains.send(frame)) http_chains.send(frame);
        };
        // HTTPS requests do not reuse their numbers.
        chain_deps.release = [&node_chains](const portus::ChainDestination& to) { node_chains.release(to); };
        chain_deps.goes_on = [&control_db](const portus::ChainRecord& chain) {
            excubitor::operations::OperationStore asked_before(*control_db);
            return excubitor::operations::OperationChains::goes_on(chain, asked_before);
        };
        chain_deps.stop_units = [&colab_chains](const portus::ChainKey& key, const std::vector<std::string>&) {
            if (colab_chains) colab_chains->stop_units(key);
        };
        chain_deps.now_ms = epoch_ms;
        chain_deps.log = log_to("excubitor.chain");
        chain_deps.options.max_body_bytes = portus::kChainJsonMaxEnvelopeBytes;
        auto operations = excubitor::chain::service_operations();
        std::ranges::move(excubitor::chain::launch_operations(), std::back_inserter(operations));
        std::ranges::move(excubitor::operations::operation_chain_declarations(), std::back_inserter(operations));
        operations.push_back(excubitor::vault::secret_chain_declaration());
        operations.push_back(excubitor::operations::peer_operation_declaration());
        operations.push_back(excubitor::operations::bundle_chain_declaration());
        operations.push_back(excubitor::aws_compute::job_chain_declaration());
        std::ranges::move(excubitor::colab::peer_chain_declarations(), std::back_inserter(operations));
        operations.push_back(excubitor::revisor_build::dispatch_chain_declaration());
        chains = std::make_unique<excubitor::chain::ServiceChains>(std::move(chain_deps), std::move(operations));
        chains->start();
        http_chains.use(*chains);
        node_chains.use(*chains);
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }
    excubitor::chain::ServiceLifecycleDeps lifecycle_deps;
    lifecycle_deps.request = excubitor::local_control::request_service_units;
    lifecycle_deps.done = [&monitor] { monitor->sync_docker_soon(); };
    lifecycle_deps.log = log_to("excubitor.chain");
    excubitor::chain::ServiceLifecycle service_lifecycle(*chains, std::move(lifecycle_deps));
    excubitor::chain::ServiceLaunch service_launch(*chains, service_lifecycle);
    // The entrance for other services: shut until the settings have a key for it.
    const auto log_link = [](const std::string& message) { log_named("excubitor.service-link", 30, message, Json::object()); };
    const auto service_link = read_link_config(settings);
    excubitor::chain::ServiceNode service_node(service_link.link.value_or(excubitor::chain::ServiceLink{}), {}, log_link);
    excubitor::chain::ServiceExecutions service_executions({.chains = chains.get(),
                                                            .lifecycle = &service_lifecycle,
                                                            .carriage = &node_chains,
                                                            .ledger = chain_ledger.get(),
                                                            .store = executions.get(),
                                                            .catalog = [&catalog_state] { return catalog_state.get(); },
                                                            .has_scope = [&service_node](const std::string& service, const std::string& scope) { return service_node.has_scope(service, scope); },
                                                            .now_ms = epoch_ms,
                                                            .new_id = excubitor::local_control::random_uuid,
                                                            .log = log_to("excubitor.chain")});
    be::add_chain_routes(router, http_chains);
    be::add_control_routes(router, {&catalog_state, &control, control_db.get(), [&monitor] { monitor->sync_docker_soon(); },
                                    log_to("excubitor.control"), &http_chains, &service_lifecycle});
    const std::string ars_root = excubitor::catalog::ars_root(excubitor::env::process_reader(), root);
    be::LaunchRoutesDeps launch_deps;
    launch_deps.catalog = &catalog_state;
    launch_deps.control = &control;
    launch_deps.database = control_db.get();
    launch_deps.downtime = &monitor->downtime();
    launch_deps.service_env = &service_env;
    launch_deps.fragments = [&root, ars_root] {
        excubitor::catalog::FragmentContext context;
        context.cwd = root;
        context.ars_root = ars_root;
        return context;
    };
    launch_deps.reload_catalog = [&reload_catalog](const std::string& reason) {
        if (const std::string failed = reload_catalog(reason); !failed.empty()) throw std::runtime_error(failed);
    };
    launch_deps.now_ms = epoch_ms;
    launch_deps.log = log_to("excubitor.launch");
    launch_deps.chains = &http_chains;
    launch_deps.launch = &service_launch;
    be::add_launch_routes(router, launch_deps);
    be::add_config_routes(router, {&settings, launch_deps.reload_catalog, [](const std::string& url, const std::string& content) {
                                       excubitor::daily::send_discord_webhook(url, content, [](const auto& request) { return lapilli::http::fetch(request); });
                                   }});
    // The other nodes: their own connection, since their questions come from the listener's threads.
    namespace fed = excubitor::federation;
    std::unique_ptr<excubitor::db::SharedDatabase> mesh_db;
    std::unique_ptr<fed::MeshNode> mesh_node;
    try {
        mesh_db = std::make_unique<excubitor::db::SharedDatabase>(db_path);
        mesh_node = std::make_unique<fed::MeshNode>(excubitor::env::process_reader(), *mesh_db, log_by_name);
        (void)mesh_node->mesh_token();
        const auto resealed = mesh_node->peers().reseal_legacy();
        if (resealed.resealed + resealed.failed > 0) {
            log_line(30, "peer secrets resealed with the stored master key", Json{{"resealed", resealed.resealed}, {"failed", resealed.failed}});
        }
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }
    service_env.set_vault_source(mesh_node->vault_source());

    excubitor::vault::SharedVault vault(excubitor::secrets::vault_dir(excubitor::env::process_reader()));
    be::VaultRoutesDeps vault_deps;
    vault_deps.vault = &vault;
    vault_deps.vault_source = mesh_node->vault_source();
    vault_deps.cache_allowed = [&catalog_state](const std::string& code) {
        const auto catalog = catalog_state.get();
        const Json* service = be::find_service(*catalog, code);
        return service == nullptr || excubitor::fields::boolean(*service, "vault_cache_fallback").value_or(true);
    };
    vault_deps.allowlist = router_options.allowlist;
    vault_deps.peer_exists = [&mesh_node](const std::string& id) { return mesh_node->peers().get(id).has_value(); };
    vault_deps.master_secret = [] { return excubitor::secrets::MasterKeys(excubitor::env::process_reader()).current(); };
    if (lapilli::text::ascii_lower(lapilli::text::js_trim(excubitor::env::get("EXCUBITOR_SECRET_AGENT_LEGACY_TOKEN").value_or(""))) != "reject") {
        vault_deps.legacy_token = agent_token;
    }
    vault_deps.now_ms = epoch_ms;
    vault_deps.log = log_by_name;
    excubitor::vault::SecretChains secret_chains({chains.get(), &vault, vault_deps.vault_source, vault_deps.cache_allowed, log_to("excubitor.secrets.agent")});
    vault_deps.chains = &http_chains;
    vault_deps.secret_chains = &secret_chains;
    be::add_vault_routes(router, vault_deps);
    be::add_release_routes(router, {root, [&catalog_state] { return *catalog_state.get(); }, log_to("excubitor.release")});
    be::ClusterRoutesDeps cluster_deps;
    cluster_deps.vault = &vault;
    cluster_deps.port = [&catalog_state](const std::string& code) -> std::optional<int> {
        const auto catalog = catalog_state.get();
        const Json* service = be::find_service(*catalog, code);
        const auto port = service == nullptr ? std::nullopt : excubitor::fields::number(*service, "port");
        return port ? std::optional(static_cast<int>(*port)) : std::nullopt;
    };
    cluster_deps.now_ms = epoch_ms;
    cluster_deps.log = log_by_name;
    be::add_cluster_routes(router, cluster_deps);
    excubitor::pg_backup::AdminDeps backup_deps;
    backup_deps.vault = &vault;
    backup_deps.port = [port = cluster_deps.port] { return port(excubitor::local_postgres::kCode); };
    backup_deps.job_env = [&catalog_state] {
        const auto catalog = catalog_state.get();
        const Json* service = be::find_service(*catalog, excubitor::pg_backup::kCode);
        const Json* env = service == nullptr ? nullptr : excubitor::fields::member(*service, "env");
        return env == nullptr ? Json(Json::object()) : *env;
    };
    backup_deps.now_ms = epoch_ms;
    backup_deps.tools = excubitor::pg_backup::real_tools({backup_deps.paths.bin_dir});
    excubitor::pg_backup::Admin pg_backup(std::move(backup_deps));
    const auto pg_backup_turn = be::add_pg_backup_routes(router, pg_backup, log_by_name);
    // The copies go by their age also while the nightly job is stopped; not beside a restore or a publish, the next hour will do.
    excubitor::monitor::PeriodicTask pg_backup_prune({
        [&pg_backup, pg_backup_turn] { (void)pg_backup_turn->run("prune", [&pg_backup] { return pg_backup.prune(); }, false); },
        [] { return std::chrono::milliseconds(std::chrono::hours(1)); },
        [](const std::string& error) { log_line(40, "pg-backup prune failed", Json{{"err", error}}); },
        std::chrono::minutes(2),
    });
    be::TerminalRoutesDeps terminal_deps;
    terminal_deps.vault_dir = excubitor::secrets::vault_dir(excubitor::env::process_reader());
    terminal_deps.environment = &vault;
    terminal_deps.now_ms = epoch_ms;
    terminal_deps.new_id = [] { return excubitor::local_control::random_uuid(); };
    terminal_deps.log = log_to("excubitor.terminal");
    be::add_terminal_routes(router, terminal_deps);

    std::unique_ptr<fed::MeshListener> mesh_listener;
    const auto listener_status = [&mesh_listener] { return mesh_listener ? mesh_listener->status() : fed::ListenerStatus{}; };
    fed::MeshServiceOptions mesh_options;
    mesh_options.env = &excubitor::env::process_reader();
    mesh_options.node = mesh_node.get();
    mesh_options.database = mesh_db.get();
    mesh_options.catalog = &catalog_state;
    mesh_options.vault = &vault;
    mesh_options.self = self_info(*catalog_state.get(), root, node);
    mesh_options.version = [&versions] {
        const Json runtime = versions.runtime();
        return runtime.is_string() ? runtime.get<std::string>() : std::string("unknown");
    };
    mesh_options.health = [&monitor] { return monitor->health(); };
    mesh_options.alerts = [&memory] { return memory->resource_alerts()["alerts"]; };
    mesh_options.listener = listener_status;
    mesh_options.discord = [&settings] { return read_discord_config(settings); };
    mesh_options.send = [](const std::string& url, const std::string& content) {
        excubitor::daily::send_discord_webhook(url, content, [](const auto& request) { return lapilli::http::fetch(request); });
    };
    std::optional<be::OperationRoutesDeps> operation_deps;
    mesh_options.operations = [&operation_deps](const fed::Caller& caller, const be::LocalRequest& request) {
        return operation_deps ? be::answer_peer_operation(*operation_deps, caller, request) : std::nullopt;
    };
    std::unique_ptr<be::Colab> colab;
    mesh_options.colab = [&colab](const fed::Caller& caller, const be::LocalRequest& request) {
        return colab ? colab->answer_peer(caller, request) : std::nullopt;
    };
    const auto boot_hash = mesh_options.self.git_hash;
    mesh_options.now_ms = epoch_ms;
    mesh_options.log = log_by_name;
    fed::MeshService mesh(std::move(mesh_options));
    fed::MeshListenerOptions listener_options;
    listener_options.env = &excubitor::env::process_reader();
    listener_options.default_port = fed::mesh_port_of(*catalog_state.get());
    listener_options.handle = [&mesh](const be::LocalRequest& request) {
        auto answer = mesh.peer_route(request);
        return answer ? std::move(*answer) : be::json_response(Json{{"error", "not_found"}}, 404);
    };
    listener_options.body_limit = fed::MeshService::body_limit;
    listener_options.body_bytes = fed::MeshService::max_body();
    listener_options.log = log_to("excubitor.federation.listener");
    mesh_listener = std::make_unique<fed::MeshListener>(std::move(listener_options));
    be::add_federation_routes(router, {&excubitor::env::process_reader(), &mesh, &mesh_node->peers(), mesh_db.get(), &catalog_state,
                                       fed::local_node_name(excubitor::env::process_reader()), listener_status,
                                       [] { return excubitor::local_control::random_uuid(); }, epoch_ms, log_to("excubitor.federation")});
    if (const Json auth = fed::describe_mesh_auth(excubitor::env::process_reader()); auth["warning"].is_string()) {
        log_line(40, auth["warning"].get<std::string>(), Json{{"mesh_auth", auth}});
    }
    const excubitor::update::Checkouts checkouts(excubitor::env::get("EXCUBITOR_ARS_ROOT"));
    const excubitor::update::UpdateSteps update_steps(checkouts, {});
    be::Updates updates({&catalog_state, &checkouts, epoch_ms, positive_env("EXCUBITOR_UPDATE_CACHE_MS", 300000), log_to("excubitor.update")});
    // What is asked of this node. Its own connection: a step is written while a build runs for minutes.
    namespace ops = excubitor::operations;
    std::unique_ptr<excubitor::db::SharedDatabase> operations_db;
    try {
        operations_db = std::make_unique<excubitor::db::SharedDatabase>(db_path);
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }
    const excubitor::process::ExecCapture run_command = [](const std::string& command, const std::vector<std::string>& arguments, const std::string& cwd,
                                                           std::chrono::milliseconds timeout, bool shell) {
        return excubitor::process::exec_capture(command, arguments, cwd, timeout, shell);
    };
    const auto new_id = [] { return excubitor::local_control::random_uuid(); };
    ops::OperationStore operation_store(*operations_db);
    excubitor::update::WorkSlots work_slots;
    const excubitor::update::ApplyDeps apply_deps{control_db.get(), &update_steps, &control, new_id, &work_slots};
    ops::Permits permits;
    ops::Approvals approvals;
    ops::SiteTokens site_tokens;
    // The other sites, over the connection between services: only at the address the administrator's file gives.
    const auto address_of = [](const fed::PeerLink& peer) { return celeritas::PeerAddress{.service = peer.service, .url = peer.url, .local = false}; };
    const auto ask_site = [&service_node, address_of](const fed::PeerLink& peer, std::uint16_t operation, const portus::Json& params, std::chrono::milliseconds wait) {
        return service_node.call(address_of(peer), operation, excubitor::chain::kOwnContractVersion, params, wait);
    };
    const auto chains_at = [&service_node, address_of](const fed::PeerLink& peer) { return service_node.chains_at(address_of(peer)); };
    const auto credential = [&service_node](const std::string& service) { return service_node.credential(service); };
    std::atomic<bool> links_over = false;
    excubitor::chain::HeldFiles held_files(epoch_ms);
    const ops::SiteClient site_client({&excubitor::env::process_reader(), &mesh_node->client(), &held_files, ask_site, chains_at, credential, [&links_over] { return !links_over; }});
    const auto is_link_key_of = [&service_node](const std::string& service, const std::string& key) { return service_node.is_key_of(service, key); };
    const ops::ReauthorizeDeps reauthorize{&excubitor::env::process_reader(), &mesh_node->peers(), &mesh_node->client(), &mesh.auth(), epoch_ms,
                                           [ask_site, &mesh, is_link_key_of](const fed::PeerLink& peer, const ops::ApprovedScope& approved) {
                                               const auto call = [&](const portus::Json& params, std::chrono::milliseconds wait) {
                                                   return ask_site(peer, excubitor::chain::kSiteGrantRenew, params, wait);
                                               };
                                               return ops::renew_over_link(peer, approved, mesh.auth(), is_link_key_of, call, epoch_ms);
                                           }};
    ops::ExecuteDeps execute_deps;
    execute_deps.catalog = [&catalog_state] { return catalog_state.get(); };
    execute_deps.database = operations_db.get();
    execute_deps.store = &operation_store;
    execute_deps.steps = &update_steps;
    execute_deps.slots = &work_slots;
    execute_deps.apply = apply_deps;
    execute_deps.control = &control;
    execute_deps.exec = run_command;
    execute_deps.root = root;
    execute_deps.workspace_root = checkouts.workspace_root();
    execute_deps.boot_hash = boot_hash;
    execute_deps.mesh.download = [&mesh_node, &site_client](const fed::RemotePeer& peer, const std::string& repository, const std::string& destination) {
        auto linked = site_client.bundle(peer, repository, destination);
        return linked ? std::move(*linked) : mesh_node->client().bundle(peer, repository, destination);
    };
    execute_deps.mesh.approve = [](const std::string& repository, const std::string& file) {
        ops::require_approved_bundle(excubitor::env::process_reader(), repository, file);
    };
    execute_deps.mesh.exec = run_command;
    execute_deps.mesh.steps = &update_steps;
    execute_deps.concordia = {&excubitor::env::process_reader(), &mesh_node->client(), &site_tokens, epoch_ms,
                              [](const lapilli::http::ClientRequest& request) { return lapilli::http::fetch(request); }};
    execute_deps.bootstrap.env = &excubitor::env::process_reader();
    execute_deps.bootstrap.root = root;
    execute_deps.bootstrap.ars_root = ars_root;
    execute_deps.bootstrap.load_catalog = [&root] { return excubitor::catalog::load_root_catalog(excubitor::env::process_reader(), root).catalog; };
    execute_deps.bootstrap.control = &control;
    execute_deps.bootstrap.exec = run_command;
    execute_deps.bootstrap.mesh = execute_deps.mesh;
    execute_deps.bootstrap.run_script = [&node](const std::string& script, const std::vector<std::string>& arguments, const std::string& cwd,
                                                const std::vector<std::pair<std::string, std::string>>& variables) {
        return excubitor::bootstrap::run_node_script(node, script, arguments, cwd, variables);
    };
    execute_deps.bootstrap.service_token = [](const std::string& code) {
        return excubitor::secrets::service_agent_token(code, excubitor::secrets::MasterKeys(excubitor::env::process_reader()).current());
    };
    excubitor::revisor_build::ExecutorDeps build_deps;
    build_deps.env = &excubitor::env::process_reader();
    build_deps.now_ms = epoch_ms;
    build_deps.log = log_to("excubitor.revisor-build");
    execute_deps.build = [build_deps](const ops::Job& job, const Json&) { return excubitor::revisor_build::execute_build(job, build_deps); };
    ops::RecoveryDeps recovery;
    recovery.catalog = execute_deps.catalog;
    recovery.store = &operation_store;
    recovery.control = &control;
    recovery.root = root;
    recovery.own_pid = current_pid();
    recovery.plan = [](const auto& generation) { return ops::plan_supervisor_restart(generation, ops::real_restart_context()); };
    recovery.restart = [](const ops::RestartCommand& command) { (void)ops::real_restart_context().run(command.command, command.args); };
    ops::RunnerDeps runner_deps;
    runner_deps.database = operations_db.get();
    runner_deps.store = &operation_store;
    runner_deps.permits = &permits;
    runner_deps.site_tokens = &site_tokens;
    runner_deps.execute = [&execute_deps](const ops::Job& job) { return ops::execute(job, execute_deps); };
    runner_deps.recover_self = [&recovery](ops::Record& operation, const std::string& expected, const std::atomic<bool>& stopping,
                                            excubitor::update::Progress& progress) {
        ops::recover_self(operation, expected, stopping, recovery, progress);
    };
    runner_deps.find_peer = [&mesh_node](const std::string& id) { return mesh_node->peers().get(id); };
    runner_deps.reauthorize = [&reauthorize](const ops::Record& operation) { return ops::reauthorize_queued(operation, reauthorize); };
    runner_deps.now_ms = epoch_ms;
    runner_deps.log = log_to("excubitor.federation.operations");
    runner_deps.slots = &work_slots;
    const auto occupies = [&catalog_state, ars_root](const ops::Record& operation) { return ops::occupancy_of(operation, *catalog_state.get(), ars_root); };
    runner_deps.occupies = occupies;
    // Before the runner: it is followed until the last request ended.
    std::optional<ops::OperationChains> operation_chains;
    runner_deps.resumed = [&operation_chains](const ops::Record& operation, const std::atomic<bool>& stopping) { return operation_chains->resumed(operation, stopping); };
    runner_deps.follower = [&operation_chains](const std::string& id) { return operation_chains->follower(id); };
    ops::OperationRunner operation_runner(std::move(runner_deps));
    work_slots.on_freed([&operation_runner] { operation_runner.wake(); });
    operation_deps.emplace();
    operation_deps->env = &excubitor::env::process_reader();
    operation_deps->catalog = &catalog_state;
    operation_deps->store = &operation_store;
    operation_deps->accept = {&excubitor::env::process_reader(), operations_db.get(), &operation_store, &operation_runner, &permits, &site_tokens,
                              {&update_steps, run_command, root}, new_id, epoch_ms};
    ops::OperationChainsDeps operation_chain_deps;
    operation_chain_deps.chains = chains.get();
    operation_chain_deps.lifecycle = &service_lifecycle;
    operation_chain_deps.accept = operation_deps->accept;
    operation_chain_deps.slots = &work_slots;
    operation_chain_deps.occupies = occupies;
    operation_chain_deps.log = log_to("excubitor.federation.operations");
    operation_chains.emplace(std::move(operation_chain_deps));
    operation_deps->chains = &http_chains;
    operation_deps->operation_chains = &*operation_chains;
    be::add_update_routes(router, updates, {&catalog_state, &checkouts, control_db.get(), apply_deps, &http_chains, &*operation_chains, operation_deps->accept});
    operation_deps->reauthorize = reauthorize;
    operation_deps->approvals = &approvals;
    operation_deps->builds = {&mesh_node->peers(),
                              [&mesh_node](const fed::RemotePeer& peer, const fed::MeshClient::Call& call) { return mesh_node->client().call(peer, call); },
                              &approvals, epoch_ms, [&node](const std::string& revisor, const std::string& exchange, const std::string& directory) {
                                  return excubitor::revisor_build::ingest_with_revisor(node, revisor, exchange, directory);
                              },
                              [&site_client](const fed::RemotePeer& peer, const std::string& id, const std::string& body) { return site_client.request_build(peer, id, body); },
                              [&site_client](const fed::RemotePeer& peer, const std::string& id) { return site_client.read_build(peer, id); }};
    ops::PeerOperationsDeps peer_operation_deps;
    peer_operation_deps.chains = chains.get();
    peer_operation_deps.env = &excubitor::env::process_reader();
    peer_operation_deps.client = &mesh_node->client();
    peer_operation_deps.approvals = &approvals;
    peer_operation_deps.chains_at = chains_at;
    peer_operation_deps.credential = credential;
    peer_operation_deps.now_ms = epoch_ms;
    ops::PeerOperations peer_operations(std::move(peer_operation_deps));
    operation_deps->peer_operations = &peer_operations;
    ops::SiteOperations site_operations({chains.get(), &node_chains, &*operation_chains, operation_deps->accept, execute_deps.catalog, reauthorize, &approvals, is_link_key_of, epoch_ms});
    ops::SiteSources site_sources({chains.get(), &node_chains, &held_files, &mesh.auth(), is_link_key_of, execute_deps.catalog, run_command, epoch_ms});
    excubitor::revisor_build::SiteBuilds site_builds({chains.get(), &node_chains, &held_files, &*operation_chains, &site_client, &mesh.auth(), is_link_key_of,
                                                      {&excubitor::env::process_reader(), execute_deps.catalog, operation_deps->accept, build_deps.is_mac, build_deps.arch}});
    excubitor::chain::OwnWork own_work;
    // For Concordia alone: what is computed elsewhere costs money, and what is built runs what it is given.
    const auto may_compute = [&service_node](const std::string& service) { return service == "concordia" && service_node.has_scope(service, "compute:control"); };
    excubitor::revisor_build::DispatchDeps dispatched_builds = operation_deps->builds;
    dispatched_builds.call = [&mesh_node, &links_over](const fed::RemotePeer& peer, const fed::MeshClient::Call& call) {
        auto ends = call;
        ends.cancel = &links_over;
        return mesh_node->client().call(peer, ends);
    };
    dispatched_builds.ingest = [&node, &links_over](const std::string& revisor, const std::string& exchange, const std::string& directory) {
        return excubitor::revisor_build::ingest_with_revisor(node, revisor, exchange, directory, &links_over);
    };
    const auto build_input = [&catalog_state](const std::string& id) { return excubitor::revisor_build::dispatch_input(excubitor::env::process_reader(), *catalog_state.get(), id); };
    excubitor::revisor_build::DispatchChains dispatch_chains({chains.get(), &node_chains, build_input, dispatched_builds, may_compute, log_to("excubitor.federation.operations")});
    operation_deps->exec = run_command;
    operation_deps->now_ms = epoch_ms;
    operation_deps->is_mac = build_deps.is_mac;
    operation_deps->arch = build_deps.arch;
    be::add_operation_routes(router, *operation_deps);
    be::Discovery discovery({&catalog_state, ars_root, epoch_ms, positive_env("EXCUBITOR_DISCOVERY_CACHE_MS", 30000), log_to("excubitor.discovery")});
    be::add_discovery_routes(router, discovery);
    be::add_review_routes(router, ars_root);
    be::add_hub_routes(router, *control_db, [&versions] {
        const Json running = versions.runtime();
        return running.is_string() ? running.get<std::string>() : std::string();
    });
    namespace fix = excubitor::auto_fix;
    std::atomic<bool> repairs_over{false};
    fix::RunnerDeps repair_deps;
    repair_deps.database = control_db.get();
    repair_deps.exec = [&repairs_over](const std::string& command, const std::vector<std::string>& arguments, const std::string& cwd,
                                       std::chrono::milliseconds timeout, bool shell) {
        return excubitor::process::exec_capture(command, arguments, cwd, timeout, shell, &repairs_over);
    };
    repair_deps.claude = [&repairs_over](const std::string& prompt, const std::string& cwd) { return fix::run_claude(prompt, cwd, &repairs_over); };
    repair_deps.restart = [&control](const std::string& code) { return control.control(code, "restart", "auto-fix"); };
    repair_deps.healthy = [&repairs_over](const std::string& url) { return fix::answers_ok(url, &repairs_over); };
    repair_deps.sleep = [&repairs_over](std::chrono::milliseconds pause) {
        for (const auto end = std::chrono::steady_clock::now() + pause; !repairs_over && std::chrono::steady_clock::now() < end;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return !repairs_over;
    };
    repair_deps.now_ms = epoch_ms;
    repair_deps.new_id = new_id;
    repair_deps.log = log_to("excubitor.auto_fix");
    const auto repair_log = repair_deps.log;
    fix::RepairRunner repairs(std::move(repair_deps));
    if (const int interrupted = repairs.end_interrupted(); interrupted > 0) {
        repair_log(40, "auto-fix runs left by an earlier process were ended", Json{{"count", interrupted}});
    }
    be::add_auto_fix_routes(router, {control_db.get(), &catalog_state, &repairs});
    fix::ConcordiaDispatcher crash_dispatcher({control_db.get(), &excubitor::env::process_reader(),
                                               [&repairs_over](const lapilli::http::ClientRequest& request) {
                                                   auto call = request;
                                                   call.cancel = &repairs_over;
                                                   return lapilli::http::fetch(call);
                                               },
                                               epoch_ms, log_to("excubitor.concordia_dispatch")});
    excubitor::monitor::PeriodicTask snoozed_tasks({
        [&] { (void)excubitor::log::wake_snoozed_tasks(*control_db, epoch_ms()); },
        [] { return std::chrono::minutes(1); },
        [](const std::string& error) { log_named("excubitor.error-detector", 40, "snoozed error tasks could not be opened again", Json{{"err", error}}); },
    });
    excubitor::monitor::PeriodicTask crash_dispatch({
        [&] { (void)crash_dispatcher.retry_pending(*catalog_state.get()); },
        [] { return std::chrono::seconds(30); },
        [](const std::string& error) { log_named("excubitor.concordia_dispatch", 40, "dispatch retry tick failed", Json{{"err", error}}); },
    });
    std::atomic<bool> aws_over{false};
    be::AwsComputeOptions aws_options;
    aws_options.database = control_db.get();
    aws_options.vault = [&vault](const std::vector<std::string>& names) { return vault.with([&names](excubitor::vault::Vault& open) { return open.values_of(names); }); };
    aws_options.transport = [&aws_over](const lapilli::http::ClientRequest& request) {
        auto call = request;
        call.cancel = &aws_over;
        return lapilli::http::fetch(call);
    };
    aws_options.allow_launch = [safe = mode.safe] { return !safe; };
    aws_options.now_ms = epoch_ms;
    aws_options.new_id = new_id;
    aws_options.log = log_to("excubitor.aws-compute");
    be::AwsCompute aws_compute(std::move(aws_options));
    aws_compute.add_routes(router);
    excubitor::aws_compute::JobChains aws_chains({chains.get(), &node_chains, &aws_compute.registry(), &aws_compute.journal(), [&aws_compute] { return aws_compute.configured(); },
                                                  [safe = mode.safe] { return !safe; }, may_compute, epoch_ms, log_to("excubitor.aws-compute")});
    be::ColabOptions colab_options;
    colab_options.database = control_db.get();
    colab_options.log = log_to("excubitor.colab");
    try {
        colab_options.settings = excubitor::colab::load_settings(excubitor::env::get("EXCUBITOR_COLAB_CONFIG_FILE"));
    } catch (const std::exception&) {
        colab_options.settings = Json::object();
        colab_options.log(50, "Invalid Colab settings; submission is disabled", Json::object());
    }
    colab_options.peers = &mesh_node->peers();
    colab_options.client = &mesh_node->client();
    colab_options.run = [](const excubitor::colab::Command& command) { return excubitor::colab::run_colab(command, epoch_ms()); };
    colab_options.allow_launch = [safe = mode.safe] { return !safe; };
    colab_options.now_ms = epoch_ms;
    colab_options.fetch = [&links_over](const lapilli::http::ClientRequest& request) {
        auto call = request;
        call.cancel = &links_over;
        return lapilli::http::fetch(call);
    };
    colab_options.new_id = [] { return excubitor::local_control::random_uuid(); };
    colab = std::make_unique<be::Colab>(std::move(colab_options));
    colab->add_routes(router);
    colab_chains = std::make_unique<excubitor::colab::PeerChains>(excubitor::colab::PeerChainsDeps{
        chains.get(), &node_chains, &held_files, [&colab](const std::string& site) { return colab->led_site(site).has_value(); },
        [&colab](const std::string& site, const char* action, const std::string& id, const Json& payload) { return colab->ask(site, action, id, payload); }, may_compute, epoch_ms});
    be::add_mcp_routes(router, {"http://127.0.0.1:" + std::to_string(port), {}, std::chrono::seconds(15)});
    // The viewer's pages are its worker's (excubitor-viewer) alone.
    for (const char* path : {"/viewer", "/viewer/*", "/api/v1/viewer/*"}) {
        router.add("ALL", path, [](const be::ApiRequest&) {
            be::LocalResponse none;
            none.status = 404;
            none.content_type = "text/plain; charset=UTF-8";
            none.body = "404 Not Found";
            return none;
        });
    }

    std::unique_ptr<be::Guards> guards;
    std::atomic<bool> entrance_failed{false};
    try {
        be::GuardOptions guard_options;
        guard_options.catalog = &catalog_state;
        guard_options.env = &excubitor::env::process_reader();
        guard_options.root = root;
        guard_options.logs_root = logs.logs_root();
        guard_options.own_programs = {excubitor::process::current_executable_path(), node};
        guard_options.own_pid = current_pid();
        guard_options.monitor = monitor.get();
        guard_options.database = control_db.get();
        guard_options.settings = &settings;
        guard_options.vault = &vault;
        guard_options.now_ms = epoch_ms;
        guard_options.new_id = new_id;
        guard_options.log = log_by_name;
        guards = std::make_unique<be::Guards>(std::move(guard_options));
    } catch (const std::exception& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error.what()}});
        relay.stop();
        return 1;
    }
    guards->add_routes(router);

    const std::string viewer_list = excubitor::node_path::join(root, "data/viewer-manifest.json");
    excubitor::monitor::PeriodicTask viewer_publisher({
        [&] {
            const Json shown = excubitor::viewer::monitor_snapshot(be::project_cards(catalog_state, *control_db));
            const auto corpus = control_db->with([](excubitor::db::Database& db) { return excubitor::supervisor::read_corpus_prefs(db); });
            excubitor::viewer::publish_manifest(viewer_list, *catalog_state.get(), corpus, shown, epoch_ms());
        },
        [] { return std::chrono::seconds(10); },
        [](const std::string& error) { log_line(40, "Viewer directory publication failed; DMZ lease will expire", Json{{"err", error}}); },
    });

    // The catalog watch: the cache keeps each fragment's last good copy.
    be::CatalogWatch catalog_watch({
        [&root] { return excubitor::catalog::root_catalog_files(excubitor::env::process_reader(), root); },
        [](const std::string& path) { return be::file_signature(path); },
        [&reload_catalog] { (void)reload_catalog("catalog change"); },
        [](int level, const std::string& message, const std::string& detail) {
            log_line(level, message, Json{{"err", detail}});
        },
    });

    be::NodeChild child;
    g_child = &child;
    std::uint16_t internal = 0;
    try {
        internal = be::pick_free_loopback_port();
        std::vector<std::string> node_args{root + "/dist/server.js"};
        node_args.insert(node_args.end(), args.modes.begin(), args.modes.end());
        child.start({node, node_args, root,
                     {{"EXCUBITOR_LISTEN_PORT", std::to_string(internal)},
                      {"EXCUBITOR_NATIVE_OWNS", be::kNativeOwned},
                      // What starts here neither installs nor asks the registry (stage 5i).
                      {"EXCUBITOR_STARTUP_NPM_CHECK", "0"},
                      {"EXCUBITOR_NATIVE_TOKEN", native_token}}});
    } catch (const std::exception& error) {
        log_line(50, "Node backend failed to start", Json{{"err", error.what()}, {"node", node}});
        relay.stop();
        return 1;
    }
    upstream = internal;
    internal_port = internal;
    relay.start();
    retention.start();
    catalog_watch.start();
    monitor->start();
    memory->start();
    try {
        logs.start();
    } catch (const std::exception& error) {
        // The routes still answer; what services write stays in their files.
        log_line(50, "the logs could not be started", Json{{"err", error.what()}});
    }
    updates.start();
    discovery.start();
    viewer_publisher.start();
    crash_dispatch.start();
    snoozed_tasks.start();
    pg_backup_prune.start();
    aws_compute.start();
    colab->start();
    mesh.start();
    operation_runner.start(boot_hash);
    mesh_listener->start();
    if (service_link.link) {
        auto operations = service_executions.operations();
        operations.push_back(secret_chains.operation(node_chains, [&service_node](const std::string& service, const std::string& scope) { return service_node.has_scope(service, scope); }));
        std::ranges::move(site_operations.operations(own_work), std::back_inserter(operations));
        std::ranges::move(site_sources.operations(own_work), std::back_inserter(operations));
        std::ranges::move(site_builds.operations(own_work), std::back_inserter(operations));
        std::ranges::move(aws_chains.operations(), std::back_inserter(operations));
        std::ranges::move(colab_chains->operations(), std::back_inserter(operations));
        operations.push_back(dispatch_chains.operation());
        try {
            service_node.open(std::move(operations));
        } catch (const std::exception& error) {
            log_named("excubitor.service-link", 50, "the entrance for other services cannot open; everything else goes on", Json{{"reason", error.what()}});
        }
    } else {
        log_named("excubitor.service-link", 30, "the entrance for other services is shut", Json{{"reason", service_link.reason}});
    }
    guards->start([&entrance_failed, &child](const std::string& error) {
        log_line(50, "Excubitor boot failed", Json{{"err", error}});
        entrance_failed = true;
        child.terminate();
    });
    // Only the everyday backend writes the file every session reads its MCP servers from.
    if (mode.safe || port != kDefaultPort) {
        log_line(30, ".mcp.json reconcile skipped (非通常起動: 共有 MCP 設定を保護)",
                 Json{{"port", port}, {"defaultPort", kDefaultPort}, {"reason", mode.safe ? "safe_mode" : "non_default_port"}});
    } else {
        try {
            const auto done = excubitor::mcp::reconcile_mcp_json(ars_root, static_cast<std::uint16_t>(port));
            if (done.reason == "parse_error") {
                log_line(40, ".mcp.json parse 失敗 → 整合をスキップ (破壊回避)", Json{{"path", done.path}, {"err", done.error}});
            } else if (done.changed) {
                log_line(30, ".mcp.json reconciled", Json{{"path", done.path}, {"reason", done.reason}});
            }
        } catch (const std::exception& error) {
            log_line(40, ".mcp.json reconcile failed (継続)", Json{{"err", error.what()}});
        }
    }
    log_line(30, "Excubitor server listening",
             Json{{"port", port}, {"node_port", static_cast<int>(internal)}, {"node_pid", child.pid()}, {"cwd", root}});

    std::mutex poll_mutex;
    std::condition_variable poll_wake;
    bool poll_done = false;
    std::thread poller([&] {
        // publishExcubitorRuntimeVersion: resolved once, before the first readiness answer.
        const auto resolve_build = [&] {
            const Json build = be::resolve_build_version(*catalog_state.get(), "excubitor", root, excubitor::env::process_reader());
            versions.set_build(build);
            return build;
        };
        const Json build = resolve_build();
        const std::string version = be::runtime_version_of(build);
        versions.set_runtime(version);
        health.set_version(version);
        log_line(30, "Excubitor runtime version published",
                 Json{{"version", version},
                      {"versionSource", build.is_object() ? build["patch_source"] : Json("unversioned")},
                      {"gitHash", build.is_object() ? build["git_hash"] : Json(nullptr)}});
        const std::chrono::milliseconds build_ttl(positive_env("EXCUBITOR_BUILD_VERSION_CACHE_MS", 60000));
        auto build_read = std::chrono::steady_clock::now();
        bool node_ready = false;
        std::unique_lock lock(poll_mutex);
        while (!poll_done) {
            lock.unlock();
            excubitor::supervisor::LoopbackFailure failure;
            const auto response = excubitor::supervisor::loopback_get(internal, "/health", std::chrono::milliseconds(1000), &failure);
            std::optional<Json> body;
            if (response && response->ok()) body = lapilli::json::try_parse(response->body, {}, nullptr);
            const bool answered = body && body->is_object();
            health.record(answered, child.pid());
            // A Node backend that just came up has none of the results yet.
            if (answered && !node_ready) {
                monitor->push_all();
                memory->push();
            }
            node_ready = answered;
            if (std::chrono::steady_clock::now() - build_read >= build_ttl) {
                (void)resolve_build();
                build_read = std::chrono::steady_clock::now();
            }
            lock.lock();
            poll_wake.wait_for(lock, std::chrono::seconds(1), [&] { return poll_done; });
        }
    });

    const int code = child.wait();
    {
        std::lock_guard lock(poll_mutex);
        poll_done = true;
    }
    poll_wake.notify_all();
    poller.join();
    const bool unguarded = entrance_failed;
    repairs_over = true;
    guards->stop();
    crash_dispatch.stop();
    snoozed_tasks.stop();
    pg_backup_prune.stop();
    aws_over = true;
    aws_compute.stop();
    mesh_listener->stop();
    // Its runtime at Google is given back, if that is quick; otherwise the next process does it.
    (void)colab->stop(std::chrono::seconds(5));
    // A build may go on for half an hour: this process ends without it, and the next one says it was interrupted.
    links_over = true;
    const bool operations_ended = operation_runner.stop(std::chrono::seconds(3));
    peer_operations.stop();
    service_node.stop();
    own_work.stop();
    site_sources.stop();
    aws_chains.stop();
    colab_chains->stop();
    dispatch_chains.stop();
    service_lifecycle.stop();
    secret_chains.stop();
    chains->stop();
    node_chains.shut();
    mesh.stop();
    mesh_node->stop();
    updates.stop();
    discovery.stop();
    viewer_publisher.stop();
    {
        std::error_code gone;
        std::filesystem::remove(lapilli::fs::from_utf8(viewer_list), gone);
    }
    logs.stop();
    memory->stop();
    monitor->stop();
    catalog_watch.stop();
    retention.stop();
    relay.stop();
    g_child = nullptr;
    const bool asked = g_stopping && !unguarded;
    if (asked) log_line(30, "stopping Excubitor server", Json{{"reason", "signal"}});
    else if (!unguarded) log_line(50, "Node backend exited", Json{{"code", code}});
    const int status = unguarded ? 1 : asked ? 0 : code;
    if (!operations_ended) std::_Exit(status);
    return status;
}
