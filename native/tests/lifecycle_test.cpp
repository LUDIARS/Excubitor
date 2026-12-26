// Domain: service-startup
// Stage 3c-2c: the lifecycle of a spawned service. The breakaway start (adopted once its creation
// time is confirmed, the instance rows, the start records), its failures, the reservation rules,
// a start superseded by a stop, the child start with its exit, the restart policy (backoff,
// rebuild, the limit's error task), stopping a child, and ServiceExecutor's start / restart.
#include "lapilli/test/check.hpp"

#include "db/sqlite.hpp"
#include "db/excubitor_schema.hpp"
#include "process/lifecycle.hpp"
#include "supervisor/deploy_notice.hpp"
#include "supervisor/service_executor.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace pr = excubitor::process;
namespace sv = excubitor::supervisor;
using excubitor::test::TempDir;
using lapilli::Json;
using namespace std::chrono_literals;

namespace {

constexpr pr::EpochMs kNow = 1786320000000;

Json parse(const std::string& text) { return lapilli::json::parse(text); }

std::string throws_message(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "(no throw)";
}

/** Fake children: wait_child blocks until the test (or a fake kill) ends the pid. */
class FakeChildren {
public:
    long long spawn() {
        std::lock_guard lock(mutex_);
        return next_pid_++;
    }
    void end(long long pid, pr::ChildExit exit) {
        {
            std::lock_guard lock(mutex_);
            exits_[pid] = exit;
        }
        changed_.notify_all();
    }
    pr::ChildExit wait(long long pid) {
        std::unique_lock lock(mutex_);
        changed_.wait(lock, [&] { return exits_.count(pid) > 0; });
        return exits_[pid];
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<long long, pr::ChildExit> exits_;
    long long next_pid_ = 5000;
};

struct Recorder {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> rows;
    std::vector<std::string> errors;
    int builds = 0;
    int spawns = 0;

    void add_row(const std::string& row) {
        // Told under the lock: a test that sees the row may end, and this object with it.
        std::lock_guard lock(mutex);
        rows.push_back(row);
        changed.notify_all();
    }
    bool wait_for(const std::function<bool()>& ready, std::chrono::milliseconds timeout = 5s) {
        std::unique_lock lock(mutex);
        return changed.wait_for(lock, timeout, ready);
    }
};

pr::LifecycleDeps fake_deps(const TempDir& dir, Recorder& recorder, FakeChildren& children) {
    pr::LifecycleDeps deps;
    deps.log.cwd = dir.str();
    deps.log.dir_env = dir.file("logs");
    std::filesystem::create_directories(lapilli::fs::from_utf8(dir.file("logs")));
    deps.record = [&recorder](const std::string& code, const std::string& state, std::optional<long long> pid,
                              std::optional<long long> exit_code, std::optional<pr::EpochMs>) {
        recorder.add_row(code + ":" + state + ":" + (pid ? std::to_string(*pid) : "null") + ":" +
                         (exit_code ? std::to_string(*exit_code) : "null"));
    };
    deps.raise_error_task = [&recorder](const std::string& code, const std::string& summary, const std::optional<std::string>&) {
        std::lock_guard lock(recorder.mutex);
        recorder.errors.push_back(code + ":" + summary);
        recorder.changed.notify_all();
    };
    deps.clear_port = [](const Json&, std::optional<long long>) {};
    deps.supervisor_env = [] { return pr::EnvList{{"PATH", "/bin"}, {"INFISICAL_CLIENT_SECRET", "x"}}; };
    deps.version = [](const Json&) { return std::string("1.2.3"); };
    deps.resolve = [](const std::string& command, const std::optional<std::string>&, const pr::EnvList&) {
        return pr::ResolvedCommand{command, false, {}};
    };
    deps.spawn_outside_job = [](const pr::SpawnRequest&) { return 4242LL; };
    deps.spawn_child = [&children, &recorder](const pr::SpawnRequest&) {
        {
            std::lock_guard lock(recorder.mutex);
            ++recorder.spawns;
        }
        return children.spawn();
    };
    deps.wait_child = [&children](long long pid) { return children.wait(pid); };
    deps.wait_identity = [](long long pid, pr::EpochMs) {
        return pr::IdentityOutcome{pr::IdentityOutcome::Result::ok, {pid, kNow}};
    };
    deps.is_alive = [](long long) { return false; };
    deps.tree_kill = [&children](long long pid) { children.end(pid, {std::nullopt, std::string("SIGTERM")}); };
    deps.build = [&recorder](const Json&, const std::string&) {
        {
            std::lock_guard lock(recorder.mutex);
            ++recorder.builds;
        }
        pr::ServiceBuildResult build;
        build.result.ok = true;
        build.result.code = 0;
        build.skipped = true;
        build.command = "(no build_command)";
        return build;
    };
    deps.infisical = [](const Json&) { return std::nullopt; };
    deps.now = [] { return kNow; };
    deps.restart_delay = [](long long) { return 1ms; };
    return deps;
}

std::string read_text(const std::string& path) {
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), 1 << 20);
    return read.status == lapilli::fs::ReadStatus::ok ? read.bytes : std::string();
}

Json node_service(const TempDir& dir, const std::string& extra = "") {
    return parse(R"({"code":"svc","runtime":"node","cwd":")" + dir.str() + R"(","command":"node server.js","restart_policy":"on-failure","max_restart":2)" +
                 extra + "}");
}

} // namespace

LAPILLI_TEST("env helpers: the supervisor's credentials are dropped, later values win") {
    LAPILLI_CHECK(pr::inheritable_supervisor_env({{"A", "1"}, {"INFISICAL_CLIENT_ID", "x"}, {"INFISICAL_CLIENT_SECRET", "y"}}) ==
                  (pr::EnvList{{"A", "1"}}));
    const auto merged = pr::merge_env({{"A", "1"}, {"B", "2"}}, {{"B", "3"}, {"C", "4"}});
    LAPILLI_CHECK(merged == (pr::EnvList{{"A", "1"}, {"B", "3"}, {"C", "4"}}));
#ifdef _WIN32
    LAPILLI_CHECK(pr::merge_env({{"Path", "a"}}, {{"PATH", "b"}}) == (pr::EnvList{{"PATH", "b"}}));
#endif
    pr::EnvList env{{"X", "1"}};
    pr::set_env(env, "X", "2");
    LAPILLI_CHECK(env == (pr::EnvList{{"X", "2"}}));
}

LAPILLI_TEST("breakaway start: adopted after the identity check, rows and start records written") {
    TempDir dir;
    Recorder recorder;
    FakeChildren children;
    pr::ProcessRegistry registry;
    auto deps = fake_deps(dir, recorder, children);
    deps.outside_job = true;
    pr::EnvList seen_env;
    std::vector<std::string> deployed;
    deps.deployed = [&deployed](const Json&, const std::string& version, const pr::SpawnedProcess& started) {
        deployed.push_back(started.code + " " + version + " " + std::to_string(started.restart_count));
    };
    deps.spawn_outside_job = [&seen_env](const pr::SpawnRequest& request) {
        seen_env = request.env;
        return 4242LL;
    };
    pr::ProcessManager manager(registry, deps);
    pr::SpawnOptions options;
    options.env = {{"API_KEY", "k"}};
    const auto spawned = manager.spawn_service(node_service(dir), options);
    LAPILLI_CHECK_EQ(spawned.pid, 4242LL);
    LAPILLI_CHECK(deployed == std::vector<std::string>{"svc 1.2.3 0"});
    LAPILLI_CHECK(!spawned.child);
    LAPILLI_CHECK(registry.is_adopted("svc"));
    LAPILLI_CHECK(registry.desired("svc") == pr::ProcessRegistry::DesiredState::running);
    LAPILLI_CHECK(recorder.rows == (std::vector<std::string>{"svc:pending:null:null", "svc:pending:4242:null", "svc:running:4242:null"}));
    LAPILLI_CHECK(pr::lookup_env(seen_env, "API_KEY") == std::optional<std::string>("k"));
    LAPILLI_CHECK(pr::lookup_env(seen_env, "EXCUBITOR_SERVICE_VERSION") == std::optional<std::string>("1.2.3"));
    LAPILLI_CHECK(!pr::lookup_env(seen_env, "INFISICAL_CLIENT_SECRET"));
    const std::string out = read_text(dir.file("logs/svc.out.log"));
    LAPILLI_CHECK(out.find("===== start strategy=job-breakaway restart=0 version=1.2.3") != std::string::npos);
    LAPILLI_CHECK(out.find("spawned pid=4242 strategy=job-breakaway") != std::string::npos);

    // A second start while it is managed is refused by the reservation.
    LAPILLI_CHECK_EQ(throws_message([&] { manager.spawn_service(node_service(dir), {}); }),
                     std::string("service svc is already managed or being started"));
}

/** Concordia's side of a notice: what it was sent, and what it answers (0: not there). */
struct NoticeDesk {
    Recorder seen;
    std::atomic<int> answers = 200;

    sv::DeployNotifier::Fetch fetch() {
        return [this](const lapilli::http::ClientRequest& request) {
            // Read before the row that lets the test go on and change it.
            const int status = answers;
            seen.add_row(request.method + " " + request.url + " " + request.body);
            if (status == 0) throw std::runtime_error("offline");
            lapilli::http::ClientResponse response;
            response.status = status;
            return response;
        };
    }
};

sv::ServiceDeployed deployed(const std::string& code, const std::string& hash) { return {code, hash, "1.0.0", "2026-09-11T00:00:00.000Z", 1}; }

std::size_t notices_left(excubitor::db::SharedDatabase& database) {
    return database.with([](excubitor::db::Database& db) { return db.all("SELECT id FROM deploy_notices").size(); });
}

const excubitor::test::FakeEnv& concordia_env() {
    static const excubitor::test::FakeEnv env({{"EXCUBITOR_CONCORDIA_URL", "http://127.0.0.1:9/base"}, {"EXCUBITOR_CONCORDIA_DISPATCH_TOKEN", "t"}});
    return env;
}

LAPILLI_TEST("deploy notice: only another commit than last time is told") {
    excubitor::db::SharedDatabase database(":memory:", true);
    database.with([](excubitor::db::Database& db) { excubitor::db::ensure_excubitor_schema(db); });
    NoticeDesk desk;
    sv::DeployNotifier notifier(database, concordia_env(), desk.fetch(), [](int, const std::string&, const Json&) {});
    notifier.service_started(deployed("svc", "first"));
    notifier.service_started(deployed("svc", "first"));
    notifier.service_started({"svc", std::nullopt, "1.0.0", "", 0});
    notifier.service_started(deployed("svc", "second"));
    LAPILLI_CHECK(desk.seen.wait_for([&] { return desk.seen.rows.size() == 1; }));
    LAPILLI_CHECK_EQ(desk.seen.rows[0], std::string(R"(POST http://127.0.0.1:9/v1/events/service-deployed {"code":"svc","previousHash":"first","currentHash":"second","version":"1.0.0","startedAt":"2026-09-11T00:00:00.000Z","restartCount":1})"));
}

LAPILLI_TEST("deploy notice: sent again until Concordia takes it, also by the next supervisor, and then no more") {
    excubitor::db::SharedDatabase database(":memory:", true);
    database.with([](excubitor::db::Database& db) { excubitor::db::ensure_excubitor_schema(db); });
    NoticeDesk desk;
    Recorder told;
    const sv::DeployNotifier::Log log = [&told](int, const std::string&, const Json& fields) { told.add_row(lapilli::json::stringify(fields)); };
    const sv::DeployNoticeTimes times{10ms, 20ms, 1h};
    desk.answers = 0;
    {
        sv::DeployNotifier notifier(database, concordia_env(), desk.fetch(), log, times);
        for (const char* hash : {"first", "second", "third"}) notifier.service_started(deployed("svc", hash));
        LAPILLI_CHECK(desk.seen.wait_for([&] { return desk.seen.rows.size() >= 4; }));
    }
    // The first one alone was tried, and the same failure is said once.
    for (const auto& row : desk.seen.rows) LAPILLI_CHECK(row.contains(R"("currentHash":"second")"));
    LAPILLI_CHECK(told.rows == std::vector<std::string>{R"({"code":"svc","err":"offline"})"});
    LAPILLI_CHECK_EQ(notices_left(database), std::size_t{2});

    desk.seen.rows.clear();
    desk.answers = 202;
    {
        sv::DeployNotifier notifier(database, concordia_env(), desk.fetch(), log, times);
        LAPILLI_CHECK(desk.seen.wait_for([&] { return desk.seen.rows.size() == 2; }));
        std::this_thread::sleep_for(60ms);
    }
    LAPILLI_CHECK_EQ(desk.seen.rows.size(), std::size_t{2});
    LAPILLI_CHECK(desk.seen.rows[0].contains(R"("currentHash":"second")"));
    LAPILLI_CHECK(desk.seen.rows[1].contains(R"("currentHash":"third")"));
    LAPILLI_CHECK_EQ(notices_left(database), std::size_t{0});
}

LAPILLI_TEST("deploy notice: one that Concordia refuses doesn't hold up the others; one it will never take, or an old one, is given up") {
    excubitor::db::SharedDatabase database(":memory:", true);
    database.with([](excubitor::db::Database& db) {
        excubitor::db::ensure_excubitor_schema(db);
        db.run("INSERT INTO deploy_notices (service_code, body, created_at) VALUES ('old', '{}', 1)");
    });
    NoticeDesk desk;
    Recorder told;
    desk.answers = 503;
    sv::DeployNotifier notifier(
        database, concordia_env(), desk.fetch(), [&told](int, const std::string&, const Json& fields) { told.add_row(lapilli::json::stringify(fields)); },
        {10ms, 20ms, 1h});
    LAPILLI_CHECK(told.wait_for([&] { return told.rows.size() == 1; }));
    LAPILLI_CHECK_EQ(told.rows[0], std::string(R"({"code":"old","err":"too old"})"));
    for (const char* code : {"a", "b"}) {
        notifier.service_started(deployed(code, "first"));
        notifier.service_started(deployed(code, "second"));
    }
    LAPILLI_CHECK(told.wait_for([&] { return told.rows.size() == 3; }));
    LAPILLI_CHECK_EQ(told.rows[2], std::string(R"({"code":"b","err":"HTTP 503"})"));
    LAPILLI_CHECK_EQ(notices_left(database), std::size_t{2});
    desk.answers = 400;
    LAPILLI_CHECK(told.wait_for([&] { return told.rows.size() == 5; }));
    for (const char* code : {"a", "b"}) {
        LAPILLI_CHECK(std::find(told.rows.begin(), told.rows.end(), R"({"code":")" + std::string(code) + R"(","err":"HTTP 400"})") != told.rows.end());
    }
}

LAPILLI_TEST("breakaway start failures: exited at once, or the start superseded by a stop") {
    TempDir dir;
    Recorder recorder;
    FakeChildren children;
    pr::ProcessRegistry registry;
    auto deps = fake_deps(dir, recorder, children);
    deps.outside_job = true;
    deps.wait_identity = [](long long, pr::EpochMs) { return pr::IdentityOutcome{pr::IdentityOutcome::Result::exited, {}}; };
    {
        pr::ProcessManager manager(registry, deps);
        const std::string message = throws_message([&] { manager.spawn_service(node_service(dir), {}); });
        LAPILLI_CHECK(message.rfind("service svc exited immediately after breakaway spawn (pid=4242); the process is gone", 0) == 0);
        LAPILLI_CHECK(!registry.is_managed("svc"));
        LAPILLI_CHECK_EQ(recorder.rows.back(), std::string("svc:crashed:null:null"));
        LAPILLI_CHECK(read_text(dir.file("logs/svc.err.log")).find("[excubitor-start-failure] start failed: service svc exited") !=
                      std::string::npos);
    }

    // prepare_env stands in for the slow part of a start; a stop arrives meanwhile.
    deps.wait_identity = [](long long pid, pr::EpochMs) { return pr::IdentityOutcome{pr::IdentityOutcome::Result::ok, {pid, kNow}}; };
    deps.prepare_env = [&registry](const Json&, const pr::EnvList& env) {
        registry.mark_stopped("svc");
        return env;
    };
    pr::ProcessManager manager(registry, deps);
    LAPILLI_CHECK_EQ(throws_message([&] { manager.spawn_service(node_service(dir), {}); }),
                     std::string("service svc start canceled by a newer lifecycle request"));
    LAPILLI_CHECK(!registry.has_reservation("svc"));

    registry.suspend_restarts();
    LAPILLI_CHECK_EQ(throws_message([&] { manager.spawn_service(node_service(dir), {}); }),
                     std::string("service svc start canceled: supervisor is shutting down"));
}

LAPILLI_TEST("child start: a crash restarts with backoff until max_restart, then an error task") {
    TempDir dir;
    Recorder recorder;
    FakeChildren children;
    pr::ProcessRegistry registry;
    auto deps = fake_deps(dir, recorder, children);
    deps.outside_job = false;
    pr::ProcessManager manager(registry, deps);
    const auto first = manager.spawn_service(node_service(dir), {});
    LAPILLI_CHECK(first.child);
    LAPILLI_CHECK_EQ(first.pid, 5000LL);
    LAPILLI_CHECK(registry.validate("svc"));

    // Exit 1 three times: two restarts (max_restart 2), then the limit.
    long long pid = first.pid;
    for (int round = 1; round <= 2; ++round) {
        children.end(pid, {1, std::nullopt});
        const long long next = pid + 1;
        LAPILLI_CHECK(recorder.wait_for([&] { return recorder.spawns == round + 1; }));
        LAPILLI_CHECK(recorder.wait_for([&] {
            return !recorder.rows.empty() && recorder.rows.back() == "svc:running:" + std::to_string(next) + ":null";
        }));
        pid = next;
    }
    LAPILLI_CHECK_EQ(recorder.builds, 2);
    LAPILLI_CHECK(registry.child("svc")->restart_count == 2);
    children.end(pid, {1, std::nullopt});
    LAPILLI_CHECK(recorder.wait_for([&] { return !recorder.errors.empty(); }));
    LAPILLI_CHECK_EQ(recorder.errors.at(0), std::string("svc:restart limit reached (max=2, exit_code=1, signal=none)"));
    LAPILLI_CHECK(!registry.is_managed("svc"));
    LAPILLI_CHECK(read_text(dir.file("logs/svc.out.log")).find("===== start strategy=child restart=2") != std::string::npos);
    // The thread of the last restart still gives its reservation back; the registry must be there for that.
    (void)registry.wait_for_pending_spawn("svc");
    std::this_thread::sleep_for(50ms);
}

LAPILLI_TEST("child stop: an intentional stop records stopped and never restarts; a clean exit is not restarted on-failure") {
    TempDir dir;
    Recorder recorder;
    FakeChildren children;
    pr::ProcessRegistry registry;
    auto deps = fake_deps(dir, recorder, children);
    deps.outside_job = false;
    pr::ProcessManager manager(registry, deps);
    manager.spawn_service(node_service(dir), {});
    LAPILLI_CHECK(manager.kill_service("svc"));
    LAPILLI_CHECK(recorder.wait_for([&] { return recorder.rows.back() == "svc:stopped:null:null"; }));
    std::this_thread::sleep_for(50ms);
    LAPILLI_CHECK_EQ(recorder.spawns, 1);
    LAPILLI_CHECK(!registry.is_managed("svc"));
    LAPILLI_CHECK(!manager.kill_service("svc"));

    const auto again = manager.spawn_service(node_service(dir), {});
    children.end(again.pid, {0, std::nullopt});
    LAPILLI_CHECK(recorder.wait_for([&] { return recorder.rows.back() == "svc:stopped:null:0"; }));
    std::this_thread::sleep_for(50ms);
    LAPILLI_CHECK_EQ(recorder.spawns, 2);
}

LAPILLI_TEST("ServiceExecutor start and restart: environment, build and spawn as Node reports them") {
    TempDir dir;
    Recorder recorder;
    FakeChildren children;
    pr::ProcessRegistry registry;
    auto deps = fake_deps(dir, recorder, children);
    deps.outside_job = false;
    pr::ProcessManager manager(registry, deps);
    bool build_ok = true;
    sv::ServiceExecutorDeps executor_deps;
    const std::string cwd = dir.str();
    executor_deps.catalog = [cwd] {
        return parse(R"({"services":[{"code":"svc","runtime":"node","cwd":")" + cwd +
                     R"(","command":"node a.js","restart_policy":"no","max_restart":0,"required_env":["TOKEN"]},
            {"code":"bare","runtime":"node","cwd":")" + cwd + R"(","command":"node b.js","restart_policy":"no","max_restart":0}]})");
    };
    executor_deps.registry = &registry;
    executor_deps.manager = &manager;
    pr::EnvList inject{{"TOKEN", "t"}};
    executor_deps.inject_env = [&inject](const Json&) { return inject; };
    std::function<void()> while_building = [] {};
    executor_deps.kill_port.listeners = [] { return std::vector<pr::PortListener>{}; };
    executor_deps.build = [&build_ok, &while_building](const Json&, const std::string&) {
        while_building();
        pr::ServiceBuildResult build;
        build.result.ok = build_ok;
        build.result.code = build_ok ? 0 : 2;
        build.result.stderr_text = build_ok ? "" : "compile error";
        build.command = "npm run build";
        return build;
    };
    sv::ServiceExecutor executor(executor_deps);
    const auto value = [&](const std::string& action, const std::string& code = "svc", Json parameters = nullptr) {
        sv::Request request;
        request.parameters = std::move(parameters);
        request.operation_id = "11111111-1111-4111-8111-111111111111";
        request.target_kind = "service";
        request.code = code;
        request.action = action;
        request.actor = "test";
        const Json response = executor.execute(request);
        return lapilli::json::stringify(response.at("payload").at("value"));
    };

    LAPILLI_CHECK_EQ(value("start"),
                     std::string(R"({"ok":true,"stdout":"build ok\nspawned pid=5000","stderr":"","exit_code":0,"command":"spawn node:svc"})"));
    LAPILLI_CHECK_EQ(value("start"), std::string(R"j({"ok":true,"stdout":"already running","stderr":"","exit_code":0,"command":"(noop)"})j"));
    LAPILLI_CHECK_EQ(value("restart"),
                     std::string(R"({"ok":true,"stdout":"build ok\nrestarted pid=5001","stderr":"","exit_code":0,"command":"restart svc"})"));
    LAPILLI_CHECK_EQ(registry.managed_pid("svc"), std::optional<long long>(5001));

    build_ok = false;
    // What the caller has built is not built again, so this one cannot fail on it.
    LAPILLI_CHECK_EQ(value("restart", "svc", Json{{"build", "never"}}),
                     std::string(R"({"ok":true,"stdout":"restarted pid=5002","stderr":"","exit_code":0,"command":"restart svc"})"));
    LAPILLI_CHECK_EQ(value("restart"),
                     std::string(R"({"ok":false,"stdout":"","stderr":"compile error","exit_code":2,"command":"npm run build"})"));
    LAPILLI_CHECK_EQ(registry.managed_pid("svc"), std::optional<long long>(5002)); // a failed build leaves it running
    build_ok = true;

    // An emergency during the build is a wish to stop: the restart does not bring the service back.
    while_building = [&value] { (void)value("kill-port", "svc", Json{{"port", 3000}}); };
    const int spawned = recorder.spawns;
    LAPILLI_CHECK_EQ(value("restart"),
                     std::string(R"({"ok":false,"stdout":"","stderr":"service svc was stopped by an emergency action during the restart","exit_code":-1,"command":"restart svc"})"));
    LAPILLI_CHECK_EQ(recorder.spawns, spawned);
    LAPILLI_CHECK(registry.desired("svc") == pr::ProcessRegistry::DesiredState::stopped);
    while_building = [] {};

    LAPILLI_CHECK_EQ(value("stop"), std::string(R"({"ok":true,"stdout":"stopped","stderr":"","exit_code":0,"command":"kill svc"})"));
    inject = {};
    LAPILLI_CHECK_EQ(value("start"),
                     std::string(R"({"ok":false,"stdout":"","stderr":"service svc missing required env: TOKEN","exit_code":-1,"command":"resolveStartupEnv"})"));
    LAPILLI_CHECK(registry.desired("svc") == pr::ProcessRegistry::DesiredState::stopped);
    LAPILLI_CHECK(!registry.is_managed("svc"));
}
