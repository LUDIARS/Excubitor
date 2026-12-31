// Domain: local-control
// Stage 3d-2b: the supervisor executable's parts. service-runner-args.test.ts, the supervisor
// log's lines and fatal path, supervisor-version.json, and LocalControlSupervisor over a real
// endpoint (a backend that cannot start, a catalog given directly): start, requests, close.
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"

#include "local_control/transport.hpp"
#include "supervisor/local_control_supervisor.hpp"
#include "supervisor/service_runner_args.hpp"
#include "supervisor/supervisor_log.hpp"
#include "supervisor/supervisor_version.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace sv = excubitor::supervisor;
namespace lc = excubitor::local_control;
using lapilli::Json;
using namespace std::chrono_literals;

namespace {

std::string joined(const std::vector<std::pair<std::string, std::string>>& vars) {
    std::string out;
    for (const auto& [name, value] : vars) out += (out.empty() ? "" : ",") + name + "=" + value;
    return out;
}

std::string error_of(const std::vector<std::string>& args, const std::optional<std::string>& configured = std::nullopt) {
    try {
        sv::service_runner_environment(args, configured);
    } catch (const std::invalid_argument& error) {
        return error.what();
    }
    return "";
}

struct TempRoot {
    std::filesystem::path path;
    TempRoot() {
        path = std::filesystem::temp_directory_path() / ("excubitor-runner-" + lapilli::crypto::random_hex(8));
        std::filesystem::create_directories(path);
    }
    ~TempRoot() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    [[nodiscard]] std::string str() const { return lapilli::fs::to_utf8(path); }
};

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    return text.str();
}

std::string test_endpoint() {
    const std::string name = "excubitor-native-runner-" + lapilli::crypto::random_hex(8);
#ifdef _WIN32
    return "\\\\.\\pipe\\" + name;
#else
    return (std::filesystem::temp_directory_path() / (name + ".sock")).string();
#endif
}

Json round_trip(const std::string& endpoint, const std::string& line) {
    lc::ExchangeOptions options;
    options.endpoint = endpoint;
    options.timeout = 10000ms;
    return Json::parse(lc::exchange_line(options, line));
}

/** A backend that never starts (no Node in the tests). */
sv::BackendDeps unstartable_backend() {
    sv::BackendDeps deps;
    deps.spawn = [](const std::string&) -> long long { throw std::runtime_error("no backend in tests"); };
    deps.wait_exit = [](long long) { return sv::BackendExit{}; };
    deps.signal = [](long long, bool) { return false; };
    deps.is_alive = [](long long) { return false; };
    deps.probe_health = [] {
        sv::HealthProbe probe;
        probe.error = "connect ECONNREFUSED";
        return probe;
    };
    deps.wait_until_ready = [](long long) {};
    deps.terminate_adopted = [](long long) {};
    deps.new_token = [] { return std::string("token"); };
    return deps;
}

} // namespace

LAPILLI_TEST("service runner: arguments, the configured name and the forced modes") {
    LAPILLI_CHECK_EQ(joined(sv::service_runner_environment({}, std::nullopt)),
                     std::string("EXCUBITOR_SERVICE_MODE=1,EXCUBITOR_SAFE_MODE=0"));
    LAPILLI_CHECK_EQ(joined(sv::service_runner_environment({"--service-name=Excubitor.dev", "--port=0080"}, std::nullopt)),
                     std::string("EXCUBITOR_SERVICE_NAME=Excubitor.dev,EXCUBITOR_PORT=80,EXCUBITOR_SERVICE_MODE=1,EXCUBITOR_SAFE_MODE=0"));
    LAPILLI_CHECK_EQ(joined(sv::service_runner_environment({}, std::string("  configured_1  "))),
                     std::string("EXCUBITOR_SERVICE_NAME=configured_1,EXCUBITOR_SERVICE_MODE=1,EXCUBITOR_SAFE_MODE=0"));
    LAPILLI_CHECK_EQ(joined(sv::service_runner_environment({"--service-name=arg"}, std::string("configured"))),
                     std::string("EXCUBITOR_SERVICE_NAME=arg,EXCUBITOR_SERVICE_MODE=1,EXCUBITOR_SAFE_MODE=0"));
    LAPILLI_CHECK_EQ(joined(sv::service_runner_environment({}, std::string("   "))),
                     std::string("EXCUBITOR_SERVICE_MODE=1,EXCUBITOR_SAFE_MODE=0"));
    LAPILLI_CHECK_EQ(error_of({"--service-name=a", "--service-name=b"}), std::string("duplicate --service-name argument"));
    LAPILLI_CHECK_EQ(error_of({"--port=1", "--port=2"}), std::string("duplicate --port argument"));
    LAPILLI_CHECK_EQ(error_of({"--service-name=a b"}), std::string("invalid service name 'a b' (allowed: A-Z a-z 0-9 _ . -)"));
    LAPILLI_CHECK_EQ(error_of({"--service-name="}), std::string("invalid service name '' (allowed: A-Z a-z 0-9 _ . -)"));
    LAPILLI_CHECK_EQ(error_of({}, std::string("bad/name")), std::string("invalid service name 'bad/name' (allowed: A-Z a-z 0-9 _ . -)"));
    LAPILLI_CHECK_EQ(error_of({"--port=0"}), std::string("invalid port '0' (expected 1..65535)"));
    LAPILLI_CHECK_EQ(error_of({"--port=65536"}), std::string("invalid port '65536' (expected 1..65535)"));
    LAPILLI_CHECK_EQ(error_of({"--port=-1"}), std::string("invalid port '-1' (expected 1..65535)"));
    LAPILLI_CHECK_EQ(error_of({"--port="}), std::string("invalid port '' (expected 1..65535)"));
    LAPILLI_CHECK_EQ(error_of({"--safe"}),
                     std::string("unsupported argument '--safe'; expected --service-name=<name> or --port=<1..65535>"));
}

LAPILLI_TEST("supervisor log: pino lines, the level threshold and the file") {
    LAPILLI_CHECK_EQ(sv::format_log_line(30, 1700000000123, "excubitor.supervisor", 42, Json{{"signal", "SIGINT"}}, "stopping"),
                     std::string(R"({"level":30,"time":1700000000123,"name":"excubitor.supervisor","pid":42,"signal":"SIGINT","msg":"stopping"})"));
    LAPILLI_CHECK_EQ(sv::log_level_value("warn"), 40);
    LAPILLI_CHECK_EQ(sv::log_level_value("nope"), 0);
    TempRoot root;
    const std::string path = sv::supervisor_log_path(root.str());
    LAPILLI_CHECK(path.find("process-logs") != std::string::npos);
    {
        sv::SupervisorLogOptions options;
        options.level = "warn";
        options.to_stdout = false;
        options.pid = 7;
        options.now_ms = [] { return 5LL; };
        sv::SupervisorLog log(path, options);
        log.info("n", "hidden");
        log.warn("n", "shown", Json{{"k", 1}});
        log.fatal("n", "last");
    }
    LAPILLI_CHECK_EQ(read_file(lapilli::fs::from_utf8(path)),
                     std::string("{\"level\":40,\"time\":5,\"name\":\"n\",\"pid\":7,\"k\":1,\"msg\":\"shown\"}\n"
                                 "{\"level\":60,\"time\":5,\"name\":\"n\",\"pid\":7,\"msg\":\"last\"}\n"));
}

LAPILLI_TEST("supervisor version: the receipt and its atomic write") {
    LAPILLI_CHECK_EQ(sv::supervisor_version_text(12, "2026-12-14T00:00:00.000Z", std::string("abcdef012345")),
                     std::string(R"({"pid":12,"started_at":"2026-12-14T00:00:00.000Z","hash":"abcdef012345"})"));
    LAPILLI_CHECK_EQ(sv::supervisor_version_text(12, "t", std::nullopt), std::string(R"({"pid":12,"started_at":"t","hash":null})"));
    TempRoot root;
    sv::publish_supervisor_version(root.str(), 3, "a", std::nullopt);
    sv::publish_supervisor_version(root.str(), 4, "b", std::string("h"));
    LAPILLI_CHECK_EQ(read_file(root.path / "data" / "supervisor-version.json"), std::string(R"({"pid":4,"started_at":"b","hash":"h"})"));
    std::size_t files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(root.path / "data")) {
        (void)entry;
        ++files;
    }
    LAPILLI_CHECK_EQ(files, std::size_t{1});
}

LAPILLI_TEST("LocalControlSupervisor: starts without a backend, answers, and closes") {
    TempRoot root;
    const std::string endpoint = test_endpoint();
    sv::SupervisorLogOptions log_options;
    log_options.to_stdout = false;
    sv::SupervisorLog log(sv::supervisor_log_path(root.str()), log_options);
    sv::LocalControlSupervisorOptions options;
    options.root_dir = root.str();
    options.endpoint = endpoint;
    options.pid = 4242;
    options.log = &log;
    options.backend = unstartable_backend();
    options.reap_interval = 50ms;
    options.load_catalog = [] {
        return lapilli::json::parse(
            R"({"services":[{"code":"demo","name":"Demo","runtime":"node","cwd":"/nonexistent/demo","command":"node x.js",)"
            R"("disabled":false,"autostart":false,"depends_on":[],"required_env":[]}]})");
    };
    {
        sv::LocalControlSupervisor supervisor(options);
        supervisor.start();

        const Json excubitor = round_trip(
            endpoint, R"({"protocol_version":1,"operation_id":"op-ex","target":{"kind":"excubitor"},"action":"status","actor":"test"})");
        LAPILLI_CHECK_EQ(excubitor["ok"], Json(true));
        LAPILLI_CHECK_EQ(excubitor["payload"]["kind"], Json("excubitor-status"));

        const Json demo = round_trip(
            endpoint, R"({"protocol_version":1,"operation_id":"op-demo","target":{"kind":"service","code":"demo"},"action":"status","actor":"test"})");
        LAPILLI_CHECK_EQ(demo["ok"], Json(true));
        LAPILLI_CHECK_EQ(demo["payload"]["state"], Json("stopped"));

        const Json missing = round_trip(
            endpoint, R"({"protocol_version":1,"operation_id":"op-missing","target":{"kind":"service","code":"ghost"},"action":"status","actor":"test"})");
        LAPILLI_CHECK_EQ(missing["ok"], Json(false));
        LAPILLI_CHECK_EQ(missing["error"]["code"], Json("SERVICE_NOT_FOUND"));

        supervisor.close();
    }
    const std::string version = read_file(root.path / "data" / "supervisor-version.json");
    LAPILLI_CHECK(version.find("\"pid\":4242") != std::string::npos);
    const std::string state = read_file(root.path / "data" / "local-control-state.json");
    LAPILLI_CHECK_EQ(lapilli::json::parse(state)["supervisor"]["pid"], Json(4242));
    const std::string log_text = read_file(lapilli::fs::from_utf8(sv::supervisor_log_path(root.str())));
    LAPILLI_CHECK(log_text.find("initial Excubitor backend start failed") != std::string::npos);
    LAPILLI_CHECK(log_text.find("reconcile complete") != std::string::npos);
    // The services table got the catalog.
    LAPILLI_CHECK(std::filesystem::exists(root.path / "data" / "excubitor.sqlite"));
}
