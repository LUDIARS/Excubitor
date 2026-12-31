// Domain: mcp-server
// excubitor-remote-mcp: the MCP server Duet (claude.ai) reaches (dist/remote-mcp/main.js in Node), started by the supervisor from the checkout as
// catalog service excubitor-remote-mcp. Listens on 127.0.0.1 alone; from outside only cloudflared and the public entrance lead here.
//   excubitor-remote-mcp                                       the server; refuses to start when anything in `remote_mcp:` is missing
//   excubitor-remote-mcp status|disable|enable|revoke-all      on the same machine: the stop switch and the tokens (dist/remote-mcp/ctl.js);
//                                                              works at once, without a restart
#include "catalog/loader.hpp"
#include "catalog/roots.hpp"
#include "common/env.hpp"
#include "common/node_path.hpp"
#include "remote_mcp/app.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/http/server.hpp>
#include <lapilli/json.hpp>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstdio>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>

namespace {

using lapilli::Json;
namespace rm = excubitor::remote_mcp;

std::atomic<bool> g_stopping{false};

#ifdef _WIN32
BOOL WINAPI on_console_event(DWORD) {
    g_stopping = true;
    return TRUE;
}
long long current_pid() { return static_cast<long long>(GetCurrentProcessId()); }
#else
void on_signal(int) { g_stopping = true; }
long long current_pid() { return static_cast<long long>(::getpid()); }
#endif

long long epoch_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

/** One pino-shaped line on stdout. */
void log_line(const char* name, int level, const std::string& message, const Json& fields = Json::object()) {
    static std::mutex mutex;
    Json line = Json::object();
    line["level"] = level;
    line["time"] = epoch_ms();
    line["pid"] = current_pid();
    line["name"] = name;
    for (const auto& [key, value] : fields.items()) line[key] = value;
    line["msg"] = message;
    const std::string text = lapilli::json::stringify(line) + "\n";
    const std::lock_guard lock(mutex);
    std::fwrite(text.data(), 1, text.size(), stdout);
    std::fflush(stdout);
}

Json because(const std::exception& error) {
    Json out = Json::object();
    out["err"] = error.what();
    return out;
}

/** The `remote_mcp:` section, null when it is not declared. */
Json read_section(const std::string& root) {
    excubitor::catalog::FragmentContext context;
    context.cwd = root;
    context.ars_root = excubitor::catalog::ars_root(excubitor::env::process_reader(), root);
    const Json config = excubitor::catalog::read_runtime_config(context, excubitor::node_path::join(root, "excubitor.config.yaml"));
    return config.is_object() && config.contains("remote_mcp") ? config["remote_mcp"] : Json(nullptr);
}

int control(const std::string& root, const std::string& command) {
    rm::TokenStore store(excubitor::node_path::resolve(root, rm::db_path_of(read_section(root))), 600, 3600, epoch_ms);
    if (command == "disable") store.set_disabled(true);
    if (command == "enable") store.set_disabled(false);
    Json out = Json::object();
    out["ok"] = true;
    out["command"] = command;
    const int revoked = command == "revoke-all" ? store.revoke_all() : 0;
    out["disabled"] = store.disabled();
    const auto active = store.count_active();
    out["active"] = Json::object();
    out["active"]["access"] = active.access;
    out["active"]["refresh"] = active.refresh;
    if (command == "revoke-all") out["revoked"] = revoked;
    const std::string text = lapilli::json::stringify(out) + "\n";
    std::fwrite(text.data(), 1, text.size(), stdout);
    return 0;
}

int serve(const std::string& root) {
    // The restricted mode (spec/feature/restricted-dots-mcp.md) refuses the service control API this server calls.
    // Never start beside it: Duet would only meet refusals, and nothing here may widen that mode.
    if (const auto restricted = excubitor::env::get("EXCUBITOR_RESTRICTED"); restricted && *restricted != "0") {
        throw std::runtime_error("EXCUBITOR_RESTRICTED is set: the remote MCP server does not run in the restricted mode");
    }
    rm::AppDeps deps;
    deps.config = rm::load_config(read_section(root), excubitor::env::process_reader());
    rm::TokenStore store(excubitor::node_path::resolve(root, deps.config.db_path), deps.config.access_token_ttl_sec, deps.config.refresh_token_ttl_sec, epoch_ms);
    const int port = deps.config.listen_port;
    Json listening = Json::object();
    listening["port"] = port;
    listening["public_base_url"] = deps.config.public_base_url;
    deps.store = &store;
    if (deps.config.identity == rm::IdentitySource::cernere) {
        // The consent page is opened after a login at Cernere; no Cloudflare Access header is read.
        deps.cernere = std::make_shared<const rm::CernereLogin>(
            deps.config, [config = deps.config](const lapilli::http::ClientRequest& request) { return rm::fetch_cernere(config, request); }, epoch_ms);
        listening["identity"] = "cernere";
    } else {
#ifdef EXCUBITOR_REMOTE_MCP_LAB
        // Lab build only: the Access keys come from a local JWKS file instead of the team's certs URL.
        deps.identity = rm::access_identity(deps.config, [](const std::string&) {
            const auto file = excubitor::env::get("EXCUBITOR_REMOTE_MCP_LAB_JWKS").value_or("");
            return lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(file), 1u << 20));
        });
#else
        deps.identity = rm::access_identity(deps.config);
#endif
        listening["identity"] = "access";
    }
    deps.now_ms = epoch_ms;
    deps.audit = [](const Json& event) {
        Json line = Json::object();
        line["audit"] = true;
        for (const auto& [key, value] : event.items()) line[key] = value;
        log_line("excubitor.remote-mcp.audit", 30, "remote-mcp " + event["event"].get<std::string>() + " " + event["outcome"].get<std::string>(), line);
    };
    rm::App app(std::move(deps));

    lapilli::http::ServerOptions options;
    options.host = "127.0.0.1";
    options.port = static_cast<std::uint16_t>(port);
    options.limits.body_bytes = 2u << 20;
    options.limits.max_connections = 64;
    // A restart waits for the supervisor up to 200 s (tools.cpp).
    options.limits.write_timeout = std::chrono::seconds(30);
    options.threads = 4;
    std::atomic<int> working{0};
    lapilli::http::Server server(options, [&app, &working](lapilli::http::ServerRequest&& request, lapilli::http::Responder responder) {
        // A tool call can wait for minutes: answer off the I/O thread. The app outlives every such thread (see the end of serve).
        ++working;
        std::thread([&app, &working, request = std::move(request), responder]() mutable {
            try {
                responder.send(rm::to_server_response(app.answer(request)));
            } catch (const std::exception& error) {
                log_line("excubitor.remote-mcp", 50, "remote-mcp request failed", because(error));
                responder.send(lapilli::http::ServerResponse::text(500, "Internal Server Error", "text/plain; charset=UTF-8"));
            }
            --working;
        }).detach();
    });
    server.listen();
    server.start();
    log_line("excubitor.remote-mcp", 30, "remote-mcp listening on loopback", listening);

    auto purged_at = std::chrono::steady_clock::now();
    while (!g_stopping) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        if (std::chrono::steady_clock::now() - purged_at < std::chrono::hours(1)) continue;
        purged_at = std::chrono::steady_clock::now();
        try {
            store.purge_expired();
        } catch (const std::exception& error) {
            log_line("excubitor.remote-mcp", 40, "remote-mcp token purge failed", because(error));
        }
    }
    server.stop();
    server.wait();
    // The answers still being made use the app and the store; a restart waits 200 s at most.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(210);
    while (working > 0 && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    if (working > 0) std::_Exit(0);
    return 0;
}

} // namespace

int main(int argc, char** argv) {
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console_event, TRUE);
#else
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#endif
    const std::string root = lapilli::fs::to_utf8(std::filesystem::current_path());
    const std::string command = argc == 2 ? argv[1] : "";
    const bool known = command == "status" || command == "disable" || command == "enable" || command == "revoke-all";
    if (argc > 2 || (argc == 2 && !known)) {
        std::fputs("usage: excubitor-remote-mcp [status|disable|enable|revoke-all]\n", stderr);
        return 2;
    }
    try {
        return known ? control(root, command) : serve(root);
    } catch (const std::exception& error) {
        if (known) std::fprintf(stderr, "excubitor-remote-mcp: %s\n", error.what());
        else log_line("excubitor.remote-mcp", 60, "remote-mcp failed to start", because(error));
        return 1;
    }
}
