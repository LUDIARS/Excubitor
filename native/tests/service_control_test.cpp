// Domain: service-startup
// Stage 3c-1: stopping services. tree_kill against a real process tree, killService's adopted
// branch (verify before kill, never kill a recycled pid), kill-port and the ServiceExecutor
// responses (status / stop / kill-port, not found, disabled, the audit row).
#include "lapilli/test/check.hpp"

#include "db/sqlite.hpp"
#include "process/identity.hpp"
#include "process/registry.hpp"
#include "process/stop.hpp"
#include "process/terminate.hpp"
#include "supervisor/emergency.hpp"
#include "supervisor/service_executor.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#else
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace pr = excubitor::process;
namespace sv = excubitor::supervisor;
namespace db = excubitor::db;
using lapilli::Json;
using namespace std::chrono_literals;

namespace {

constexpr pr::EpochMs kStartedAt = 1786320000000;

Json parse(const std::string& text) { return *lapilli::json::try_parse(text); }

struct StopLog {
    std::vector<long long> killed;
    std::vector<std::string> records;
};

pr::StopDeps fake_stop(StopLog& log, bool verified, bool alive) {
    pr::StopDeps deps;
    deps.verify = [verified](long long pid, pr::EpochMs started_at) -> std::optional<pr::Identity> {
        if (!verified) return std::nullopt;
        return pr::Identity{pid, started_at};
    };
    deps.is_alive = [alive](long long) { return alive; };
    deps.tree_kill = [&log](long long pid) { log.killed.push_back(pid); };
    deps.record = [&log](const std::string& code, const std::string& state, std::optional<long long> exit_code) {
        log.records.push_back(code + ":" + state + ":" + (exit_code ? std::to_string(*exit_code) : "null"));
    };
    return deps;
}

#ifdef _WIN32
/** cmd.exe running ping: a tree of two. Returns the cmd handle and the ping pid. */
std::pair<HANDLE, long long> start_tree() {
    std::wstring command = L"cmd.exe /d /c ping -n 120 127.0.0.1 >nul";
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &info)) {
        throw std::runtime_error("CreateProcessW failed");
    }
    CloseHandle(info.hThread);
    long long child = 0;
    for (int attempt = 0; attempt < 200 && child == 0; ++attempt) {
        HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof entry;
        for (BOOL more = Process32FirstW(snapshot, &entry); more; more = Process32NextW(snapshot, &entry)) {
            if (entry.th32ParentProcessID == info.dwProcessId) child = entry.th32ProcessID;
        }
        CloseHandle(snapshot);
        if (child == 0) std::this_thread::sleep_for(25ms);
    }
    return {info.hProcess, child};
}
#endif

} // namespace

LAPILLI_TEST("tree_kill ends a process and the process it started") {
#ifdef _WIN32
    const auto [handle, child] = start_tree();
    LAPILLI_CHECK(child > 0);
    HANDLE child_handle = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(child));
    LAPILLI_CHECK(child_handle != nullptr);
    pr::tree_kill(static_cast<long long>(GetProcessId(handle)));
    LAPILLI_CHECK_EQ(WaitForSingleObject(handle, 5000), static_cast<DWORD>(WAIT_OBJECT_0));
    LAPILLI_CHECK_EQ(WaitForSingleObject(child_handle, 5000), static_cast<DWORD>(WAIT_OBJECT_0));
    CloseHandle(child_handle);
    CloseHandle(handle);
#else
    const pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", "sleep 120 & sleep 120; wait", static_cast<char*>(nullptr));
        _exit(127);
    }
    std::this_thread::sleep_for(200ms);
    // Reap the leader as Node's child handle would; the grandchild is reaped by init.
    std::thread reaper([pid] { waitpid(pid, nullptr, 0); });
    pr::tree_kill(pid);
    reaper.join();
    LAPILLI_CHECK(!pr::is_detached_tree_alive(pid));
#endif
    // An exited pid is fine.
    pr::tree_kill(0x7ffffff0LL);
}

LAPILLI_TEST("kill_service stops a verified adoption and records stopped with exit code 0") {
    pr::ProcessRegistry registry;
    registry.adopt("svc", {4242, kStartedAt});
    StopLog log;
    LAPILLI_CHECK(pr::kill_service(registry, "svc", fake_stop(log, true, true)));
    LAPILLI_CHECK(log.killed == std::vector<long long>{4242});
    LAPILLI_CHECK(log.records == std::vector<std::string>{"svc:stopped:0"});
    LAPILLI_CHECK(!registry.is_managed("svc"));
    LAPILLI_CHECK(registry.desired("svc") == pr::ProcessRegistry::DesiredState::stopped);
}

LAPILLI_TEST("kill_service never kills a recycled pid: alive means refuse, gone means stopped") {
    {
        pr::ProcessRegistry registry;
        registry.adopt("svc", {4242, kStartedAt});
        StopLog log;
        LAPILLI_CHECK_THROWS(pr::kill_service(registry, "svc", fake_stop(log, false, true)));
        LAPILLI_CHECK(log.killed.empty());
        LAPILLI_CHECK(log.records == std::vector<std::string>{"svc:crashed:null"});
        LAPILLI_CHECK(!registry.is_managed("svc"));
    }
    {
        pr::ProcessRegistry registry;
        registry.adopt("svc", {4242, kStartedAt});
        StopLog log;
        LAPILLI_CHECK(pr::kill_service(registry, "svc", fake_stop(log, false, false)));
        LAPILLI_CHECK(log.killed.empty());
        LAPILLI_CHECK(log.records == std::vector<std::string>{"svc:stopped:null"});
    }
    {
        pr::ProcessRegistry registry;
        StopLog log;
        LAPILLI_CHECK(!pr::kill_service(registry, "none", fake_stop(log, true, true)));
        LAPILLI_CHECK(log.records.empty());
    }
}

LAPILLI_TEST("kill_service keeps the adoption when the tree survives") {
    pr::ProcessRegistry registry;
    registry.adopt("svc", {4242, kStartedAt});
    StopLog log;
    auto deps = fake_stop(log, true, true);
    deps.tree_kill = [](long long) { throw pr::TerminateError("process pid=4242 did not terminate"); };
    LAPILLI_CHECK_THROWS_AS(pr::kill_service(registry, "svc", deps), pr::StopError);
    LAPILLI_CHECK(registry.is_managed("svc"));
    LAPILLI_CHECK(log.records.empty());
}

namespace {

sv::KillPortDeps fake_kill_port(std::vector<long long>& killed, std::vector<pr::PortListener> listeners,
                                sv::KillOutcome outcome = {true, "SUCCESS", "", 0}) {
    sv::KillPortDeps deps;
    deps.listeners = [listeners] { return listeners; };
    deps.kill = [&killed, outcome](long long pid) {
        killed.push_back(pid);
        return outcome;
    };
    return deps;
}

} // namespace

LAPILLI_TEST("kill_service_port kills only listeners on a declared port") {
    std::vector<long long> killed;
    const Json service = parse(R"({"code":"web","port":3000,"ports":[{"role":"admin","port":3001}]})");
    const std::vector<pr::PortListener> listeners{{3000, {11, 12}, {}, {}}, {3001, {13}, {}, {}}};

    auto result = sv::kill_service_port(service, std::nullopt, fake_kill_port(killed, listeners));
    LAPILLI_CHECK(result.ok);
    LAPILLI_CHECK(killed == (std::vector<long long>{11, 12}));
    LAPILLI_CHECK_EQ(result.stdout_text, std::string("SUCCESS\nSUCCESS"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(sv::bound_emergency_result(result)),
                     std::string(R"({"ok":true,"action":"kill-port","code":"web","port":3000,"pids":[11,12],"stdout":"SUCCESS\nSUCCESS","stderr":""})"));

    killed.clear();
    result = sv::kill_service_port(service, 3001, fake_kill_port(killed, listeners));
    LAPILLI_CHECK(killed == std::vector<long long>{13});

    killed.clear();
    result = sv::kill_service_port(service, 4000, fake_kill_port(killed, listeners));
    LAPILLI_CHECK(!result.ok);
    LAPILLI_CHECK(killed.empty());
    LAPILLI_CHECK_EQ(result.stderr_text, std::string("port 4000 is not declared for service web"));

    result = sv::kill_service_port(parse(R"({"code":"none"})"), std::nullopt, fake_kill_port(killed, listeners));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(sv::bound_emergency_result(result)),
                     std::string(R"({"ok":false,"action":"kill-port","code":"none","port":null,"pids":[],"stdout":"","stderr":"service has no port"})"));

    result = sv::kill_service_port(parse(R"({"code":"idle","port":5000})"), std::nullopt, fake_kill_port(killed, listeners));
    LAPILLI_CHECK(result.ok);
    LAPILLI_CHECK_EQ(result.stdout_text, std::string("no listener found"));
}

LAPILLI_TEST("kill_service_port reports each failed kill and spares tailscaled for tailscale_serve services") {
    std::vector<long long> killed;
    const Json service = parse(R"({"code":"web","port":3000,"tailscale_serve":true})");
    const std::vector<pr::PortListener> listeners{
        {3000, {7, 8}, {}, {{"100.64.0.10", 7, std::string("tailscaled.exe")}, {"127.0.0.1", 8, std::string("node.exe")}}}};
    const auto result = sv::kill_service_port(service, std::nullopt, fake_kill_port(killed, listeners, {false, "", "", 128}));
    LAPILLI_CHECK(killed == std::vector<long long>{8});
    LAPILLI_CHECK(!result.ok);
    LAPILLI_CHECK_EQ(result.stdout_text, std::string("killed 1 process(es)"));
    LAPILLI_CHECK_EQ(result.stderr_text, std::string("pid 8: exit 128"));
}

namespace {

sv::Request request_for(const std::string& code, const std::string& action, Json parameters = nullptr) {
    sv::Request request;
    request.operation_id = "11111111-1111-4111-8111-111111111111";
    request.target_kind = "service";
    request.code = code;
    request.action = action;
    request.actor = "test";
    request.parameters = std::move(parameters);
    return request;
}

} // namespace

LAPILLI_TEST("ServiceExecutor answers status, stop, kill-port and the refusals as Node does") {
    db::Database database(":memory:", true);
    database.exec(
        "CREATE TABLE audit_log (id INTEGER PRIMARY KEY AUTOINCREMENT, ts INTEGER NOT NULL DEFAULT (unixepoch() * 1000), "
        "actor TEXT, action TEXT NOT NULL, target_type TEXT, target_id TEXT, payload TEXT)");
    pr::ProcessRegistry registry({[](long long pid, pr::EpochMs started_at) {
                                      return pr::IdentityCheck{pr::IdentityCheck::Result::ok, {pid, started_at}};
                                  },
                                  {}});
    registry.adopt("api", {4242, kStartedAt});
    StopLog log;
    std::vector<long long> killed;
    sv::ServiceExecutorDeps deps;
    deps.catalog = [] {
        return parse(R"({"services":[{"code":"api","runtime":"node","port":3000},
            {"code":"db","runtime":"docker-compose"},{"code":"off","runtime":"node","disabled":true},
            {"code":"phone","runtime":"android"},{"code":"raw","runtime":"docker"}]})");
    };
    deps.registry = &registry;
    deps.database = &database;
    deps.stop = fake_stop(log, true, true);
    deps.kill_port = fake_kill_port(killed, {{3000, {99}, {}, {}}});
    sv::ServiceExecutor executor(deps);

    const auto text = [&](const std::string& code, const std::string& action, Json parameters = nullptr) {
        return lapilli::json::stringify(executor.execute(request_for(code, action, std::move(parameters))));
    };
    const std::string head = R"({"protocol_version":1,"operation_id":"11111111-1111-4111-8111-111111111111",)";

    LAPILLI_CHECK_EQ(text("api", "status"),
                     head + R"("ok":true,"state":"completed","payload":{"kind":"service-status","code":"api","runtime":"node","state":"running","running":true,"pid":4242}})");
    LAPILLI_CHECK_EQ(text("db", "status"),
                     head + R"("ok":true,"state":"completed","payload":{"kind":"service-status","code":"db","runtime":"docker-compose","state":"unknown","running":null,"pid":null}})");
    LAPILLI_CHECK_EQ(text("nope", "status"),
                     head + R"("ok":false,"state":"failed","error":{"code":"SERVICE_NOT_FOUND","message":"service nope is not in the catalog"}})");
    LAPILLI_CHECK_EQ(text("off", "start"),
                     head + R"("ok":false,"state":"failed","error":{"code":"SERVICE_DISABLED","message":"service off is disabled"}})");
    LAPILLI_CHECK_EQ(text("phone", "kill-port"),
                     head + R"("ok":false,"state":"failed","error":{"code":"OPERATION_FAILED","message":"Host port operations do not apply to Android services"}})");
    LAPILLI_CHECK_EQ(text("raw", "stop"),
                     head + R"j("ok":false,"state":"failed","payload":{"kind":"control-result","value":{"ok":false,"stdout":"","stderr":"runtime=docker control is not implemented in v0.1","exit_code":-1,"command":"(not implemented)"}},"error":{"code":"CONTROL_FAILED","message":"runtime=docker control is not implemented in v0.1"}})j");

    LAPILLI_CHECK_EQ(text("api", "kill-port", parse(R"({"port":3000})")),
                     head + R"("ok":true,"state":"completed","payload":{"kind":"emergency-result","value":{"ok":true,"action":"kill-port","code":"api","port":3000,"pids":[99],"stdout":"SUCCESS","stderr":""}}})");
    LAPILLI_CHECK(killed == std::vector<long long>{99});
    LAPILLI_CHECK(registry.desired("api") == pr::ProcessRegistry::DesiredState::stopped);

    LAPILLI_CHECK_EQ(text("api", "stop"),
                     head + R"("ok":true,"state":"completed","payload":{"kind":"control-result","value":{"ok":true,"stdout":"stopped","stderr":"","exit_code":0,"command":"kill api"}}})");
    LAPILLI_CHECK_EQ(text("api", "stop"),
                     head + R"("ok":false,"state":"failed","payload":{"kind":"control-result","value":{"ok":false,"stdout":"not running","stderr":"service api is not managed","exit_code":-1,"command":"kill api"}},"error":{"code":"CONTROL_FAILED","message":"service api is not managed"}})");
    LAPILLI_CHECK_EQ(text("api", "status"),
                     head + R"("ok":true,"state":"completed","payload":{"kind":"service-status","code":"api","runtime":"node","state":"stopped","running":false,"pid":null}})");

    const auto rows = database.all("SELECT actor, action, target_type, target_id, payload FROM audit_log ORDER BY id");
    LAPILLI_CHECK_EQ(rows.size(), std::size_t{3});
    LAPILLI_CHECK_EQ(db::as_text(rows[1][1]).value_or(""), std::string("service.stop"));
    LAPILLI_CHECK_EQ(db::as_text(rows[1][3]).value_or(""), std::string("api"));
    LAPILLI_CHECK_EQ(db::as_text(rows[1][4]).value_or(""),
                     std::string(R"({"ok":true,"exit_code":0,"command":"kill api","stdout_tail":"stopped","stderr_tail":""})"));
}
