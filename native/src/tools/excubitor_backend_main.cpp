// excubitor-backend: the Excubitor backend on 17332 (src/server.ts), stage 4a.
//
//   excubitor-backend [--service] [--node=<path>]
//       runs in the current directory (the Excubitor checkout). Listens on EXCUBITOR_PORT (17332),
//       starts the Node backend (dist/server.js, `--service` passed on) on a free loopback port given
//       as EXCUBITOR_LISTEN_PORT, and relays every request it does not answer itself (backend/http_relay).
//       /health is answered from the cache a background poll of the Node child fills
//       (backend/health_cache). Node is `--node`, else EXCUBITOR_NODE_PATH, else `node` on PATH.
//
// Stage 5a-1: before Node starts, this process applies every table of data/excubitor.sqlite
// (db/excubitor_schema) and then runs the liveness_history retention sweep (backend/retention_loop).
// Stage 5a-2: this process watches the catalog files (backend/catalog_watch), reads the catalog with
// a last-known-good cache and tells the Node child to reload over its internal port
// (POST /api/v1/internal/native/catalog-reload with this boot's EXCUBITOR_NATIVE_TOKEN). That path is
// not relayed from 17332.
// The Node child gets EXCUBITOR_NATIVE_OWNS naming what it must leave to this process.
//
// The Node child dies with this process (backend/node_child). When it exits, this process exits with
// its code, so the supervisor's restart policy covers both. Ctrl+C / Ctrl+Break / console close
// (SIGINT / SIGTERM elsewhere) end the child and exit 0. Listen failure: exit 1 before Node starts.
#include "backend/catalog_watch.hpp"
#include "backend/health_cache.hpp"
#include "backend/http_relay.hpp"
#include "backend/native_owned.hpp"
#include "backend/node_child.hpp"
#include "backend/retention_loop.hpp"
#include "catalog/root_catalog.hpp"
#include "common/env.hpp"
#include "db/excubitor_schema.hpp"
#include "db/retention.hpp"
#include "db/sqlite.hpp"
#include "supervisor/loopback_http.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/http/server.hpp>
#include <lapilli/json.hpp>
#include <lapilli/process.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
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

/** One pino-shaped line on stdout (data/process-logs/excubitor.out.log under the supervisor). */
void log_line(int level, const std::string& message, Json fields = Json::object()) {
    Json line = Json::object();
    line["level"] = level;
    line["time"] = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    line["name"] = "excubitor.backend";
    line["pid"] = current_pid();
    for (auto it = fields.begin(); it != fields.end(); ++it) line[it.key()] = it.value();
    line["msg"] = message;
    const std::string text = lapilli::json::stringify(line) + "\n";
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
}

struct Args {
    bool service = false;
    std::string node;
};

bool parse_args(int argc, char** argv, Args& args) {
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--service") args.service = true;
        else if (arg.rfind("--node=", 0) == 0) args.node = arg.substr(7);
        else {
            std::fprintf(stderr, "[excubitor-backend] unknown argument: %s\n", arg.c_str());
            return false;
        }
    }
    return true;
}

} // namespace

int main(int argc, char** argv) {
    Args args;
    if (!parse_args(argc, argv, args)) return 2;
    const std::string root = lapilli::fs::to_utf8(std::filesystem::current_path());

    int port = 0;
    try {
        port = lapilli::http::resolve_port(excubitor::env::get("EXCUBITOR_PORT"), 17332, "EXCUBITOR_PORT");
    } catch (const std::exception& error) {
        log_line(50, error.what());
        return 1;
    }
    std::string node = args.node;
    if (node.empty()) node = excubitor::env::get("EXCUBITOR_NODE_PATH").value_or("");
    if (node.empty()) node = lapilli::process::find_executable("node").value_or("");
    if (node.empty()) {
        log_line(50, "node was not found on PATH (set EXCUBITOR_NODE_PATH)");
        return 1;
    }

    be::HealthCache health(current_pid(), excubitor::env::get("EXCUBITOR_INSTANCE_TOKEN"));
    std::atomic<std::uint16_t> upstream{0};
    be::RelayOptions options;
    options.port = static_cast<std::uint16_t>(port);
    options.upstream_port = [&upstream] { return upstream.load(); };
    options.local = [&health](const be::LocalRequest& request) -> std::optional<be::LocalResponse> {
        if (request.path.rfind(be::kNativeInternalPrefix, 0) == 0) {
            be::LocalResponse response;
            response.status = 404;
            response.body = R"({"error":"not_found"})";
            return response;
        }
        if (request.path != "/health" || (request.method != "GET" && request.method != "HEAD")) return std::nullopt;
        const auto answer = health.answer();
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
    try {
        const auto data_dir = std::filesystem::path(lapilli::fs::from_utf8(root)) / "data";
        std::filesystem::create_directories(data_dir);
        const std::string db_path = lapilli::fs::to_utf8(data_dir / "excubitor.sqlite");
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
            else fields["liveness_deleted"] = std::stoll(detail);
            log_line(level, message, fields);
        },
    });

    // The catalog watch: the cache keeps each fragment's last good copy; only the watch thread reads.
    const std::string native_token = lapilli::crypto::random_hex(32);
    std::atomic<std::uint16_t> internal_port{0};
    excubitor::catalog::FragmentCache fragment_cache;
    be::CatalogWatch catalog_watch({
        [&root] { return excubitor::catalog::root_catalog_files(excubitor::env::process_reader(), root); },
        [](const std::string& path) { return be::file_signature(path); },
        [&] {
            try {
                const auto loaded =
                    excubitor::catalog::load_root_catalog(excubitor::env::process_reader(), root, &fragment_cache);
                for (const auto& warning : loaded.warnings) log_line(40, warning);
                log_line(30, "catalog change seen",
                         Json{{"services", loaded.catalog.contains("services") ? loaded.catalog["services"].size() : std::size_t{0}}});
            } catch (const std::exception& error) {
                log_line(40, "catalog read failed; the Node backend keeps its last catalog", Json{{"err", error.what()}});
            }
            excubitor::supervisor::LoopbackFailure failure;
            const auto response = excubitor::supervisor::loopback_request(
                internal_port.load(), "POST", std::string(be::kNativeInternalPrefix) + "catalog-reload",
                {{"x-excubitor-native-token", native_token}, {"Content-Type", "application/json"}}, std::chrono::seconds(60), &failure);
            if (!response || !response->ok()) {
                log_line(40, "catalog reload request to the Node backend failed",
                         Json{{"err", response ? "HTTP " + std::to_string(response->status) : failure.message}});
            }
        },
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
        if (args.service) node_args.emplace_back("--service");
        child.start({node, node_args, root,
                     {{"EXCUBITOR_LISTEN_PORT", std::to_string(internal)},
                      {"EXCUBITOR_NATIVE_OWNS", be::kNativeOwned},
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
    log_line(30, "Excubitor server listening",
             Json{{"port", port}, {"node_port", static_cast<int>(internal)}, {"node_pid", child.pid()}, {"cwd", root}});

    std::mutex poll_mutex;
    std::condition_variable poll_wake;
    bool poll_done = false;
    std::thread poller([&] {
        std::unique_lock lock(poll_mutex);
        while (!poll_done) {
            lock.unlock();
            excubitor::supervisor::LoopbackFailure failure;
            const auto response = excubitor::supervisor::loopback_get(internal, "/health", std::chrono::milliseconds(1000), &failure);
            std::optional<Json> body;
            if (response && response->ok()) body = lapilli::json::try_parse(response->body, {}, nullptr);
            health.record(body, child.pid());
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
    catalog_watch.stop();
    retention.stop();
    relay.stop();
    g_child = nullptr;
    if (g_stopping) {
        log_line(30, "stopping Excubitor server", Json{{"reason", "signal"}});
        return 0;
    }
    log_line(50, "Node backend exited", Json{{"code", code}});
    return code;
}
