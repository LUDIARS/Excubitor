#include "cli/cluster_commands.hpp"

#include "common/env.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "garnet/server.hpp"
#include "local_postgres/archive.hpp"
#include "local_postgres/setup.hpp"
#include "local_postgres/windows_service.hpp"
#include "secret_launcher/launch.hpp"
#include "secret_launcher/private_dir.hpp"
#include "test_clusters/pg_test.hpp"
#include "test_clusters/setup.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/js_math.hpp>
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <stdexcept>
#include <thread>

namespace excubitor::cli {
namespace {

using lapilli::Json;
using Args = std::vector<std::string>;

void write_to(std::FILE* stream, std::string_view text) {
    std::fwrite(text.data(), 1, text.size(), stream);
    std::fflush(stream);
}
void say(const std::string& name, const std::string& line) { write_to(stdout, "[" + name + "] " + line + "\n"); }
void print(const Json& value) { write_to(stdout, lapilli::json::stringify(value, 2) + "\n"); }

/** `--name <value>` */
std::optional<std::string> option(const Args& args, const std::string& name) {
    for (std::size_t i = 0; i + 1 < args.size(); ++i) {
        if (args[i] == "--" + name) return args[i + 1];
    }
    return std::nullopt;
}

/** {rotate: [...]} for `--rotate a,b`; {} without it. */
Json rotate_body(const Args& args) {
    Json body = Json::object();
    const auto given = option(args, "rotate");
    if (!given) return body;
    body["rotate"] = Json::array();
    for (const auto& name : lapilli::text::split(*given, ',')) {
        if (const std::string trimmed = lapilli::text::js_trim(name); !trimmed.empty()) body["rotate"].push_back(trimmed);
    }
    return body;
}

/** Asks the running backend; prints what it answers. Throws its reason. */
void ask_backend(const std::string& method, const std::string& path, const std::optional<Json>& body = std::nullopt) {
    lapilli::http::ClientRequest request;
    request.method = method;
    request.url = "http://127.0.0.1:" + env::get("EXCUBITOR_PORT").value_or("17332") + "/api/v1/" + path;
    if (method != "GET") request.headers = {{"content-type", "application/json"}};
    if (body) request.body = lapilli::json::stringify(*body);
    // A restore of a large database takes its time.
    request.timeout = std::chrono::hours(6);
    const auto response = lapilli::http::fetch(request);
    const Json answer = lapilli::json::try_parse(response.body).value_or(Json::object());
    if (!response.ok()) {
        const auto message = fields::text(answer, "message");
        throw std::runtime_error(message ? *message : fields::text(answer, "error").value_or("HTTP " + std::to_string(response.status)));
    }
    print(answer);
}

void install_postgres() {
    const auto paths = local_postgres::paths(env::process_reader());
    const bool installed = local_postgres::ensure_installed(paths.install_dir, local_postgres::postgres_release());
    print(Json{{"status", installed ? "installed" : "skipped"}, {"binDir", paths.bin_dir}});
}

void provision_postgres(const Args& args) {
    const auto paths = local_postgres::paths(env::process_reader());
    local_postgres::ProvisionInput input;
    input.pg_ctl = node_path::join(paths.bin_dir, "pg_ctl.exe");
    input.install_root = node_path::join(paths.root, "bin");
    input.data_dir = paths.data_dir;
    const auto sid = option(args, "worker-sid");
    input.worker_sid = sid ? *sid : secret_launcher::current_user_sid();
    input.service_exists = local_postgres::query_service() != "missing";
    const auto steps = local_postgres::provision_plan(input);
    for (const auto& argument : args) {
        if (argument != "--dry-run") continue;
        for (const auto& step : steps) write_to(stdout, "- " + step.label + "\n    " + step.command + " " + lapilli::text::js_join(step.args, " ") + "\n");
        return;
    }
    local_postgres::provision(steps, [](const std::string& line) { say(local_postgres::kCode, line); });
    say(local_postgres::kCode, "provisioned; start it from Excubitor (pg-local)");
}

void local_postgres_command(const Args& args) {
    const std::string command = args.size() > 1 ? args[1] : "";
    const std::string what = args.size() > 2 ? args[2] : "";
    if (command == "install") return install_postgres();
    if (command == "initialize") return ask_backend("POST", "local-postgres/initialize", Json::object());
    if (command == "roles") return ask_backend("POST", "local-postgres/roles", rotate_body(args));
    if (command == "status") return ask_backend("GET", "local-postgres");
    if (command == "provision") return provision_postgres(args);
    if (command != "service") throw std::runtime_error("usage: local-postgres install|initialize|provision|roles|status|service");
    if (what == "start") local_postgres::start_service();
    else if (what == "stop") local_postgres::stop_service();
    else if (what != "status") throw std::runtime_error("usage: service start|stop|status");
    say(local_postgres::kCode, local_postgres::query_service());
}

void garnet_command(const Args& args) {
    const std::string command = args.size() > 1 ? args[1] : "";
    if (command == "users") return ask_backend("POST", "garnet-app/users", rotate_body(args));
    if (command == "status") return ask_backend("GET", "garnet-app");
    if (command != "install") throw std::runtime_error("usage: garnet-app install|users|status");
    const auto paths = garnet::paths(garnet::app(), env::process_reader());
    const bool runtime = local_postgres::ensure_installed(paths.runtime_dir, local_postgres::dotnet_release());
    const bool server = local_postgres::ensure_installed(paths.garnet_dir, local_postgres::garnet_release());
    Json result = Json::object();
    result["garnet"] = server ? "installed" : "skipped";
    result["runtime"] = runtime ? "installed" : "skipped";
    result["executable"] = paths.executable;
    result["runtimeDir"] = paths.runtime_dir;
    print(result);
}

void test_clusters_command(const Args& args) {
    const std::string command = args.size() > 1 ? args[1] : "";
    if (command == "credentials") return ask_backend("POST", "test-clusters/credentials", rotate_body(args));
    if (command == "status") return ask_backend("GET", "test-clusters");
    throw std::runtime_error("usage: test-clusters credentials|status");
}

std::atomic<bool> g_stop{false};

/** The catalog's port as Excubitor passes it. */
int port_of(const std::string& variable, const std::string& code) {
    const double port = lapilli::js_math::js_to_number(env::get(variable).value_or(""));
    if (!lapilli::js_math::js_is_integer(port) || port < 1 || port > 65535) throw std::runtime_error(variable + " is not set; start this from Excubitor (catalog " + code + ")");
    return static_cast<int>(port);
}

/** Until the server ends, which is an error, or this program is asked to stop. */
template <typename Server>
void follow(Server& server, const std::string& what) {
    for (;;) {
        if (const auto exit = server.wait(std::chrono::seconds(1))) throw std::runtime_error(what + " exited " + secret_launcher::describe_exit(*exit));
        if (!g_stop) continue;
        server.stop();
        return;
    }
}

void serve_garnet(const garnet::Instance& instance) {
    garnet::StartOptions options;
    options.port = port_of(instance.port_env, instance.code);
    options.out = [](std::string_view text) { write_to(stdout, text); };
    options.err = [](std::string_view text) { write_to(stderr, text); };
    const auto server = garnet::start(instance, options);
    say(instance.code, "running on 127.0.0.1:" + std::to_string(options.port));
    follow(*server, "Garnet");
}

void serve_pg_test() {
    test_clusters::PgTestOptions options;
    options.port = port_of("PG_TEST_PORT", test_clusters::kPgTestCode);
    options.out = [](std::string_view text) { write_to(stdout, text); };
    options.err = [](std::string_view text) { write_to(stderr, text); };
    test_clusters::PgTest server(options);
    say(test_clusters::kPgTestCode, "running on 127.0.0.1:" + std::to_string(options.port));
    follow(server, "postgres");
}

/**
 * Starts the Windows service of pg-local, waits for its port and follows it. Ending this does not end the database: Excubitor ends
 * programs by force, which would be a crash for Postgres (`ex-native local-postgres service stop` is the clean way).
 */
void follow_pg_local() {
    const int port = port_of("PG_LOCAL_PORT", local_postgres::kCode);
    const std::string state = local_postgres::query_service();
    if (state == "missing") throw std::runtime_error("the Windows service is not registered; run the provision step (spec/feature/local-postgres.md)");
    if (state != "running") local_postgres::start_service();
    const auto ready = secret_launcher::tcp_ready(port);
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (local_postgres::query_service() != "running" || !ready()) {
        if (g_stop) return;
        if (std::chrono::steady_clock::now() >= until) throw std::runtime_error("not accepting connections within 120000 ms");
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
    say(local_postgres::kCode, "running on 127.0.0.1:" + std::to_string(port));
    for (int second = 0; !g_stop; ++second) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (second % 15 != 14) continue;
        if (const std::string now = local_postgres::query_service(); now != "running") throw std::runtime_error("service is " + now);
    }
}

int guarded(const std::string& name, const std::function<void()>& work) {
    try {
        work();
        return 0;
    } catch (const std::exception& error) {
        write_to(stderr, "[" + name + "] " + error.what() + "\n");
        return 1;
    }
}

} // namespace

std::optional<int> run_cluster_command(const std::vector<std::string>& args) {
    if (args.empty()) return std::nullopt;
    if (args[0] == "local-postgres") return guarded(local_postgres::kCode, [&args] { local_postgres_command(args); });
    if (args[0] == "garnet-app") return guarded(args[0], [&args] { garnet_command(args); });
    if (args[0] == "test-clusters") return guarded(args[0], [&args] { test_clusters_command(args); });
    return std::nullopt;
}

int run_cluster_service(const std::string& code) {
    std::signal(SIGINT, [](int) { g_stop = true; });
    std::signal(SIGTERM, [](int) { g_stop = true; });
    const int result = guarded(code, [&code] {
        if (code == local_postgres::kCode) return follow_pg_local();
        if (code == garnet::app().code) return serve_garnet(garnet::app());
        if (code == garnet::test().code) return serve_garnet(garnet::test());
        if (code == test_clusters::kPgTestCode) return serve_pg_test();
        throw std::runtime_error("unknown service");
    });
    return g_stop ? 1 : result;
}

} // namespace excubitor::cli
