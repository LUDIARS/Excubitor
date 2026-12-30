// Domain: local-control
// A service's start, stop and restart told unit by unit (IPC version 2): what is planned after the check, how a unit fails
// and the rest are skipped, the health check, one operation a service and a checkout, joining and reading again, and the
// record that survives the supervisor.
#include "lapilli/test/check.hpp"

#include "lapilli/crypto.hpp"
#include "local_control/client.hpp"
#include "process/launch_credential.hpp"
#include "process/lifecycle.hpp"
#include "process/port_guard.hpp"
#include "process/startup_env.hpp"
#include "supervisor/dispatcher.hpp"
#include "supervisor/response.hpp"
#include "supervisor/server.hpp"
#include "supervisor/service_executor.hpp"
#include "supervisor/state_store.hpp"
#include "supervisor/unit_operations.hpp"
#include "support/test_support.hpp"
#include "vault/vault_inject.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace lc = excubitor::local_control;
namespace pr = excubitor::process;
namespace sv = excubitor::supervisor;
using excubitor::test::TempDir;
using lapilli::Json;
using namespace std::chrono_literals;

namespace {

constexpr pr::EpochMs kNow = 1'786'320'000'000;

sv::Request request_for(const std::string& action, const std::string& id = "op-1", const std::string& code = "svc", bool built = false) {
    sv::Request request;
    request.version = sv::kUnitProtocolVersion;
    request.operation_id = id;
    request.target_kind = "service";
    request.code = code;
    request.action = action;
    request.actor = "test";
    if (built) request.parameters = Json{{"build", "never"}};
    return request;
}

/** "check:succeeded build:failed(build-failed) ..." */
std::string said(const Json& units) {
    std::string out;
    for (const auto& unit : units) {
        out += (out.empty() ? "" : " ") + unit.at("name").get<std::string>() + ":" + unit.at("status").get<std::string>();
        if (unit.contains("error")) out += "(" + unit.at("error").at("kind").get<std::string>() + ")";
    }
    return out;
}
const Json& value_of(const Json& answer) { return answer.at("payload").at("value"); }
std::string units_of(const Json& answer) { return said(value_of(answer).at("units")); }

/** A supervisor's executor on processes that do not exist. */
class Bench {
public:
    Bench() {
        std::filesystem::create_directories(lapilli::fs::from_utf8(dir.file("logs")));
        lifecycle.log.cwd = dir.str();
        lifecycle.log.dir_env = dir.file("logs");
        lifecycle.record = [](const std::string&, const std::string&, std::optional<long long>, std::optional<long long>, std::optional<pr::EpochMs>) {};
        lifecycle.raise_error_task = [](const std::string&, const std::string&, const std::optional<std::string>&) {};
        lifecycle.clear_port = [this](const Json&, std::optional<long long>) { before_spawn(); };
        lifecycle.supervisor_env = [] { return pr::EnvList{{"PATH", "/bin"}}; };
        lifecycle.version = [](const Json&) { return std::string("1.2.3"); };
        lifecycle.resolve = [](const std::string& command, const std::optional<std::string>&, const pr::EnvList&) { return pr::ResolvedCommand{command, false, {}}; };
        lifecycle.spawn_outside_job = [this](const pr::SpawnRequest&) { return ++last_pid; };
        lifecycle.wait_identity = [](long long pid, pr::EpochMs) { return pr::IdentityOutcome{pr::IdentityOutcome::Result::ok, {pid, kNow}}; };
        lifecycle.is_alive = [this](long long) { return alive.load(); };
        lifecycle.tree_kill = [](long long) {};
        lifecycle.now = [] { return kNow; };
        lifecycle.outside_job = true;
        lifecycle.stop.verify = [this](long long pid, pr::EpochMs at) -> std::optional<pr::Identity> { return alive ? std::optional(pr::Identity{pid, at}) : std::nullopt; };
        lifecycle.stop.is_alive = [this](long long) { return alive.load(); };
        lifecycle.stop.tree_kill = [this](long long) {
            if (!stop_problem.empty()) throw std::runtime_error(stop_problem);
        };
        lifecycle.stop.record = [](const std::string&, const std::string&, std::optional<long long>) {};
        registry = std::make_unique<pr::ProcessRegistry>(pr::RegistryHooks{[this](long long pid, pr::EpochMs at) {
                                                                               return pr::IdentityCheck{alive ? pr::IdentityCheck::Result::ok : pr::IdentityCheck::Result::exited, {pid, at}};
                                                                           },
                                                                           {}});
        manager = std::make_unique<pr::ProcessManager>(*registry, lifecycle);

        sv::ServiceExecutorDeps deps;
        deps.catalog = [this] { return Json{{"services", Json::array({service})}}; };
        deps.registry = registry.get();
        deps.manager = manager.get();
        deps.stop = lifecycle.stop;
        deps.inject_env = [this](const Json&) {
            before_env();
            return pr::EnvList{{"TOKEN", "t"}};
        };
        deps.build = [this](const Json&, const std::string&) {
            ++builds;
            pr::ServiceBuildResult out;
            out.command = "make";
            out.result = build;
            return out;
        };
        deps.probe = [this](const Json&) { return probe(); };
        deps.wait = [this](std::chrono::milliseconds time) {
            clock += time.count();
            return !closing;
        };
        deps.now_ms = [this] { return clock.load(); };
        executor = std::make_unique<sv::ServiceExecutor>(deps);
        service = Json{{"code", "svc"}, {"runtime", "node"}, {"cwd", dir.str()}, {"command", "node a.js"}, {"restart_policy", "no"}, {"max_restart", 0}, {"build_command", "make"}};
    }

    Json operate(const std::string& action, bool built = false) {
        sv::UnitLog units([this] { return clock.load(); });
        return executor->operate(request_for(action, "op-1", "svc", built), units);
    }

    TempDir dir;
    Json service;
    pr::LifecycleDeps lifecycle;
    std::unique_ptr<pr::ProcessRegistry> registry;
    std::unique_ptr<pr::ProcessManager> manager;
    std::unique_ptr<sv::ServiceExecutor> executor;
    std::function<void()> before_env = [] {};
    std::function<void()> before_spawn = [] {};
    std::function<std::optional<sv::HealthAnswer>()> probe = [] { return std::optional(sv::HealthAnswer{true, ""}); };
    pr::ShellResult build{true, 0, "built", "", false};
    std::string stop_problem;
    std::atomic<bool> alive{true};
    std::atomic<bool> closing{false};
    std::atomic<long long> clock{kNow};
    long long last_pid = 4200;
    int builds = 0;
};

/** The supervisor's units around a work the test holds. */
class Desk {
public:
    explicit Desk(const std::string& file) : store(lapilli::fs::from_utf8(file)) {
        sv::UnitOperationsDeps deps;
        deps.store = &store;
        deps.execute = [this](const sv::Request& request, sv::UnitLog& units) { return execute(request, units); };
        deps.checkout = [this](const std::string&) { return checkout; };
        deps.now_ms = [] { return kNow; };
        operations = std::make_unique<sv::UnitOperations>(deps);
    }
    Json run(const sv::Request& request, const sv::TellUnits& tell = {}) { return operations->run(request, queue, tell); }

    Json execute(const sv::Request& request, sv::UnitLog& units) {
        ++runs;
        units.plan({"check", "spawn"});
        units.start("check");
        units.succeed("check");
        units.start("spawn");
        {
            std::unique_lock lock(mutex);
            changed.wait(lock, [this] { return open; });
        }
        units.succeed("spawn");
        return sv::completed_response(request.operation_id, Json{{"kind", "service-operation"}, {"value", Json{{"units", units.json()}}}});
    }
    void release() {
        {
            std::lock_guard lock(mutex);
            open = true;
        }
        changed.notify_all();
    }
    bool started(int count) const {
        for (int turn = 0; turn < 1'000 && runs < count; ++turn) std::this_thread::sleep_for(5ms);
        return runs == count;
    }

    sv::UnitStore store;
    sv::TargetQueue queue;
    std::unique_ptr<sv::UnitOperations> operations;
    std::optional<std::string> checkout;
    std::atomic<int> runs{0};
    std::mutex mutex;
    std::condition_variable changed;
    bool open = false;
};

std::string code_of(const Json& answer) { return answer.at("error").at("code").get<std::string>(); }

} // namespace

LAPILLI_TEST("units: a start builds, spawns and waits for three good checks; a second start only checks") {
    Bench bench;
    const Json first = bench.operate("start");
    LAPILLI_CHECK_EQ(first.at("state"), Json("completed"));
    LAPILLI_CHECK_EQ(units_of(first), std::string("check:succeeded prepare-env:succeeded build:succeeded spawn:succeeded health-check:succeeded"));
    LAPILLI_CHECK_EQ(value_of(first).at("changed"), Json(true));
    LAPILLI_CHECK_EQ(value_of(first).at("running"), Json(true));
    LAPILLI_CHECK_EQ(value_of(first).at("pid"), Json(4201));
    LAPILLI_CHECK_EQ(value_of(first).at("health"), Json("ok"));
    LAPILLI_CHECK_EQ(value_of(first).at("units").at(4).at("result").at("checks"), Json(3));
    LAPILLI_CHECK_EQ(bench.clock.load(), kNow + 6'000);

    const Json second = bench.operate("start");
    LAPILLI_CHECK_EQ(units_of(second), std::string("check:succeeded health-check:succeeded"));
    LAPILLI_CHECK_EQ(value_of(second).at("changed"), Json(false));
    LAPILLI_CHECK_EQ(bench.builds, 1);
}

LAPILLI_TEST("units: a restart keeps the process when the build fails, and does not build what the caller built") {
    Bench bench;
    (void)bench.operate("start");
    bench.build = {false, 2, "", "compile error", false};
    const Json failed = bench.operate("restart");
    LAPILLI_CHECK_EQ(code_of(failed), std::string("CONTROL_FAILED"));
    LAPILLI_CHECK_EQ(units_of(failed), std::string("check:succeeded prepare-env:succeeded build:failed(build-failed) stop-process:skipped spawn:skipped health-check:skipped"));
    LAPILLI_CHECK_EQ(value_of(failed).at("units").at(2).at("effect"), Json("partial"));
    LAPILLI_CHECK_EQ(value_of(failed).at("running"), Json(true));
    LAPILLI_CHECK_EQ(value_of(failed).at("pid"), Json(4201));
    bench.build.timed_out = true;
    LAPILLI_CHECK_EQ(value_of(bench.operate("restart")).at("units").at(2).at("error").at("kind"), Json("build-timeout"));

    const Json done = bench.operate("restart", true);
    LAPILLI_CHECK_EQ(units_of(done), std::string("check:succeeded prepare-env:succeeded stop-process:succeeded spawn:succeeded health-check:succeeded"));
    LAPILLI_CHECK_EQ(value_of(done).at("pid"), Json(4202));
}

LAPILLI_TEST("units: a stop of what does not run changes nothing and succeeds") {
    Bench bench;
    const Json nothing = bench.operate("stop");
    LAPILLI_CHECK_EQ(nothing.at("state"), Json("completed"));
    LAPILLI_CHECK_EQ(units_of(nothing), std::string("check:succeeded"));
    LAPILLI_CHECK_EQ(value_of(nothing).at("changed"), Json(false));
    LAPILLI_CHECK_EQ(value_of(nothing).at("running"), Json(false));
    (void)bench.operate("start");
    bench.stop_problem = "did not terminate";
    const Json stuck = bench.operate("stop");
    LAPILLI_CHECK_EQ(units_of(stuck), std::string("check:succeeded stop-process:failed(stop-failed)"));
    bench.stop_problem.clear();
    LAPILLI_CHECK_EQ(units_of(bench.operate("stop")), std::string("check:succeeded stop-process:succeeded"));
}

LAPILLI_TEST("units: why a start did not happen, and whether asking again helps") {
    Bench bench;
    const auto reason = [&](std::size_t unit) {
        const Json answer = bench.operate("start", true);
        return lapilli::json::stringify(value_of(answer).at("units").at(unit).at("error"));
    };
    bench.before_env = [] { throw excubitor::vault::MissingValuesError("service svc uses Vault values that are not set: A"); };
    LAPILLI_CHECK_EQ(reason(1), std::string(R"({"kind":"env-missing","retryable":false})"));
    bench.before_env = [] { throw pr::StartupEnvError("service svc missing required env: A"); };
    LAPILLI_CHECK_EQ(reason(1), std::string(R"({"kind":"env-missing","retryable":false})"));
    bench.before_env = [] { throw std::runtime_error("vault_source_unreachable"); };
    LAPILLI_CHECK_EQ(reason(1), std::string(R"({"kind":"vault-unavailable","retryable":true})"));
    bench.before_env = [] {};
    bench.before_spawn = [] { throw pr::PortGuardError("held"); };
    LAPILLI_CHECK_EQ(reason(2), std::string(R"({"kind":"port-in-use","retryable":false})"));
    bench.before_spawn = [] { throw pr::LaunchCredentialError("no answer"); };
    LAPILLI_CHECK_EQ(reason(2), std::string(R"({"kind":"launch-credential","retryable":true})"));
    bench.before_spawn = [] { throw std::runtime_error("no such program"); };
    LAPILLI_CHECK_EQ(reason(2), std::string(R"({"kind":"spawn-failed","retryable":false})"));
    bench.service["disabled"] = true;
    const Json gone = bench.operate("start");
    LAPILLI_CHECK_EQ(code_of(gone), std::string("SERVICE_DISABLED"));
    LAPILLI_CHECK_EQ(units_of(gone), std::string("check:failed(catalog-changed)"));
}

LAPILLI_TEST("units: the health check wants three in a row, tells an exit from silence, and gives up in time") {
    {
        Bench bench;
        int asked = 0;
        bench.probe = [&asked] { return std::optional(sv::HealthAnswer{++asked != 3, ""}); };
        const Json answer = bench.operate("start");
        LAPILLI_CHECK_EQ(value_of(answer).at("units").at(4).at("result").at("checks"), Json(6));
    }
    {
        Bench bench;
        bench.probe = [] { return std::optional(sv::HealthAnswer{false, "HTTP 500"}); };
        const Json answer = bench.operate("start");
        LAPILLI_CHECK_EQ(code_of(answer), std::string("UNHEALTHY"));
        LAPILLI_CHECK_EQ(value_of(answer).at("units").at(4).at("error").at("kind"), Json("unhealthy"));
        LAPILLI_CHECK_EQ(value_of(answer).at("running"), Json(true));
        LAPILLI_CHECK_EQ(value_of(answer).at("health"), Json("failed"));
        LAPILLI_CHECK_EQ(bench.clock.load(), kNow + 120'000);
    }
    {
        Bench bench;
        bench.probe = [&bench] {
            bench.alive = false;
            return std::optional(sv::HealthAnswer{true, ""});
        };
        const Json answer = bench.operate("start");
        LAPILLI_CHECK_EQ(value_of(answer).at("units").at(4).at("error").at("kind"), Json("exited"));
        LAPILLI_CHECK_EQ(value_of(answer).at("running"), Json(false));
    }
    {
        Bench bench;
        bench.probe = [] { return std::optional<sv::HealthAnswer>(); };
        LAPILLI_CHECK_EQ(value_of(bench.operate("start")).at("health"), Json("alive"));
        bench.closing = true;
        LAPILLI_CHECK_EQ(value_of(bench.operate("restart")).at("units").back().at("error").at("kind"), Json("interrupted"));
    }
}

LAPILLI_TEST("units: a second operation is refused, the same one joins, and its answer can be read again") {
    TempDir dir;
    Desk desk(dir.file("units.json"));
    desk.checkout = "/src/repo";
    std::vector<std::string> told;
    auto first = std::async(std::launch::async, [&] {
        return desk.run(request_for("start"), [&](const Json& units) {
            told.push_back(said(units));
            return true;
        });
    });
    LAPILLI_CHECK(desk.started(1));
    LAPILLI_CHECK_EQ(code_of(desk.run(request_for("restart", "op-2"))), std::string("SERVICE_BUSY"));
    LAPILLI_CHECK_EQ(code_of(desk.run(request_for("start", "op-3", "neighbour"))), std::string("SERVICE_BUSY"));
    LAPILLI_CHECK_EQ(code_of(desk.run(request_for("stop"))), std::string("OPERATION_ID_CONFLICT"));
    LAPILLI_CHECK_EQ(code_of(desk.run(request_for("start", "op-1", "svc", true))), std::string("OPERATION_ID_CONFLICT"));
    // A client that leaves stops nothing: it is still told the end of its own call.
    std::atomic<int> heard{0};
    auto joined = std::async(std::launch::async, [&] {
        return desk.run(request_for("start"), [&](const Json&) {
            ++heard;
            return false;
        });
    });
    for (int turn = 0; turn < 1'000 && heard == 0; ++turn) std::this_thread::sleep_for(5ms);
    desk.release();
    const Json answer = first.get();
    LAPILLI_CHECK(joined.get() == answer);
    LAPILLI_CHECK_EQ(heard.load(), 1);
    LAPILLI_CHECK_EQ(told.back(), std::string("spawn:succeeded"));
    LAPILLI_CHECK(desk.run(request_for("start")) == answer);
    LAPILLI_CHECK_EQ(desk.runs.load(), 1);
    LAPILLI_CHECK(desk.queue.drain_for(0ms));
    LAPILLI_CHECK_EQ(desk.run(request_for("restart", "op-2")).at("state"), Json("completed"));
}

LAPILLI_TEST("units: the record outlives the supervisor; what was under way ends as interrupted") {
    TempDir dir;
    const std::string file = dir.file("units.json");
    const auto open = [&](sv::UnitStore& store) { return store.initialize(kNow + 5, sv::interrupted_response); };
    {
        sv::UnitStore store(lapilli::fs::from_utf8(file));
        LAPILLI_CHECK(!open(store));
        sv::UnitRecord record{"op-1", "service:svc", "restart", "auto", "test", kNow, Json::array(), nullptr};
        store.accept(record);
        sv::UnitLog units([] { return kNow; });
        units.plan({"check", "build", "spawn"});
        units.start("check");
        units.succeed("check");
        units.start("build");
        store.set_units("op-1", units.json());
        record.operation_id = "op-2";
        store.accept(record);
        store.complete("op-2", units.json(), sv::completed_response("op-2", Json{{"kind", "service-operation"}}));
    }
    sv::UnitStore store(lapilli::fs::from_utf8(file));
    LAPILLI_CHECK(!open(store));
    const Json answer = store.get("op-1").value_or(sv::UnitRecord{}).response;
    LAPILLI_CHECK_EQ(code_of(answer), std::string("INTERRUPTED"));
    LAPILLI_CHECK_EQ(units_of(answer), std::string("check:succeeded build:failed(interrupted) spawn:skipped"));
    LAPILLI_CHECK_EQ(value_of(answer).at("units").at(1).at("effect"), Json("unknown"));
    LAPILLI_CHECK_EQ(store.get("op-2").value_or(sv::UnitRecord{}).response.at("state"), Json("completed"));
    lapilli::fs::write_file_atomic(lapilli::fs::from_utf8(file), "{broken");
    LAPILLI_CHECK(open(store).has_value());
    LAPILLI_CHECK(!store.get("op-2"));
}

LAPILLI_TEST("units: a request whose record cannot be written is refused and starts nothing") {
    TempDir dir;
    sv::UnitStore store(lapilli::fs::from_utf8(dir.file("units.json")), [](const std::string&) { throw std::runtime_error("disk full"); });
    int runs = 0;
    sv::UnitOperationsDeps deps;
    deps.store = &store;
    deps.execute = [&runs](const sv::Request&, sv::UnitLog&) {
        ++runs;
        return Json::object();
    };
    deps.now_ms = [] { return kNow; };
    sv::UnitOperations operations(deps);
    sv::TargetQueue queue;
    LAPILLI_CHECK_THROWS(operations.run(request_for("start"), queue, {}));
    LAPILLI_CHECK_EQ(runs, 0);
    LAPILLI_CHECK(!store.get("op-1"));
    LAPILLI_CHECK(queue.drain_for(0ms));
}

LAPILLI_TEST("units: version 2 over the endpoint, and only for a service's start, stop and restart") {
    TempDir dir;
    Desk desk(dir.file("units.json"));
    desk.release();
    sv::StateStoreOptions memory;
    memory.persist = [](const Json&) {};
    sv::StateStore state("unused", memory);
    state.initialize(1, "2026-12-25T00:00:00.000Z");
    std::atomic<bool> daily{false};
    sv::Host host;
    host.execute_service = [](const sv::Request& request) { return sv::completed_response(request.operation_id, Json{{"kind", "service-status"}}); };
    host.operate = [&](const sv::Request& request, sv::TargetQueue& queue, const sv::TellUnits& tell) { return desk.operations->run(request, queue, tell); };
    host.daily_update_active = [&daily] { return daily.load(); };
    host.now = [] { return std::string("2026-12-25T00:00:00.000Z"); };
    sv::Dispatcher dispatcher(state, host);
    dispatcher.mark_ready();
    dispatcher.mark_catalog_ready();
    sv::ServerOptions options;
    const std::string name = "excubitor-native-test-" + lapilli::crypto::random_hex(8);
#ifdef _WIN32
    options.endpoint = "\\\\.\\pipe\\" + name;
#else
    options.endpoint = (std::filesystem::temp_directory_path() / (name + ".sock")).string();
#endif
    options.handler = [&dispatcher](const sv::Request& request) { return dispatcher.dispatch(request); };
    options.unit_handler = [&dispatcher](const sv::Request& request, const sv::TellUnits& tell) { return dispatcher.dispatch(request, tell); };
    sv::Server server(options);
    server.listen();
    lc::ClientOptions client;
    client.endpoint = options.endpoint;
    client.timeout = 10s;

    std::string last;
    const Json answer = lc::request_service_units({"op-9", "svc", "start", "test"}, [&last](const Json& units) { last = said(units); }, client);
    LAPILLI_CHECK_EQ(answer.at("protocol_version"), Json(2));
    LAPILLI_CHECK_EQ(answer.at("state"), Json("completed"));
    LAPILLI_CHECK_EQ(last, std::string("spawn:succeeded"));
    int lines = 0;
    LAPILLI_CHECK(lc::request_service_units({"op-9", "svc", "start", "test"}, [&lines](const Json&) { ++lines; }, client) == answer);
    LAPILLI_CHECK_EQ(lines, 0);

    daily = true;
    LAPILLI_CHECK_EQ(code_of(lc::request_service_units({"op-10", "svc", "stop", "test"}, [](const Json&) {}, client)), std::string("DAILY_UPDATE_ACTIVE"));
    const Json refused = lc::request_service_units({"op-11", "svc", "status", "test"}, [](const Json&) {}, client);
    LAPILLI_CHECK_EQ(refused.at("error").at("message"), Json("protocol version 2 is for a service's start, stop and restart"));
    server.close();
}

LAPILLI_TEST("units: a client that waits on hears a supervisor that is silent for longer than its timeout") {
    sv::StateStoreOptions memory;
    memory.persist = [](const Json&) {};
    sv::StateStore state("unused", memory);
    state.initialize(1, "2026-12-25T00:00:00.000Z");
    sv::Host host;
    host.operate = [](const sv::Request& request, sv::TargetQueue&, const sv::TellUnits& tell) {
        std::this_thread::sleep_for(350ms);
        (void)tell(Json::array({Json{{"name", "check"}, {"status", "running"}}}));
        std::this_thread::sleep_for(350ms);
        return sv::completed_response(request.operation_id, Json{{"kind", "service-operation"}});
    };
    host.now = [] { return std::string("2026-12-25T00:00:00.000Z"); };
    sv::Dispatcher dispatcher(state, host);
    dispatcher.mark_ready();
    dispatcher.mark_catalog_ready();
    sv::ServerOptions options;
    const std::string name = "excubitor-native-test-" + lapilli::crypto::random_hex(8);
#ifdef _WIN32
    options.endpoint = "\\\\.\\pipe\\" + name;
#else
    options.endpoint = (std::filesystem::temp_directory_path() / (name + ".sock")).string();
#endif
    options.handler = [&dispatcher](const sv::Request& request) { return dispatcher.dispatch(request); };
    options.unit_handler = [&dispatcher](const sv::Request& request, const sv::TellUnits& tell) { return dispatcher.dispatch(request, tell); };
    sv::Server server(options);
    server.listen();
    lc::ClientOptions client;
    client.endpoint = options.endpoint;
    client.timeout = 100ms;
    int waited = 0;
    client.keep_waiting = [&waited] { return ++waited > 0; };
    int lines = 0;
    const Json answer = lc::request_service_units({"op-1", "svc", "start", "test"}, [&lines](const Json&) { ++lines; }, client);
    LAPILLI_CHECK_EQ(answer.at("state"), Json("completed"));
    LAPILLI_CHECK_EQ(lines, 1);
    LAPILLI_CHECK(waited >= 2);
    client.keep_waiting = [] { return false; };
    LAPILLI_CHECK_THROWS((void)lc::request_service_units({"op-2", "svc", "start", "test"}, [](const Json&) {}, client));
    server.close();
}

LAPILLI_TEST("native startup failures expose only closed diagnostics to the CLI and unit responses") {
    Bench bench;
    bench.service["runtime"]="native";
    bench.service["exec"]="unused";
    const auto check=[&](const std::string& stage) {
        const auto result=bench.executor->control(bench.service,"start","test",true);
        LAPILLI_CHECK(!result.ok);
        LAPILLI_CHECK_EQ(result.command,"startup/"+stage);
        LAPILLI_CHECK(result.stderr_text.find("CANARY")==std::string::npos && result.stdout_text.empty());
        const auto answer=bench.operate("start",true);
        LAPILLI_CHECK(value_of(answer).at("startup_stage")==stage);
        LAPILLI_CHECK(answer.dump().find("CANARY")==std::string::npos);
    };
    bench.before_env=[] { throw std::runtime_error("vault_authorization_revoked"); };
    check("authorization");
    bench.before_env=[] { throw std::runtime_error("vault offline CANARY"); };
    check("vault-unavailable");
    bench.before_env=[] {};
    bench.before_spawn=[] { throw pr::PortGuardError("held CANARY"); };
    check("port-in-use");
    bench.before_spawn=[] { throw pr::LaunchCredentialError("credential CANARY"); };
    check("authorization");
    bench.before_spawn=[] { throw pr::SpawnError("spawn CANARY"); };
    check("spawn");
}
