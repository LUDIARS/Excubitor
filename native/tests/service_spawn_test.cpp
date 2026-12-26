// Domain: service-startup
// Stage 3c-2b: starting a service process. Windows argument quoting and the CreateProcessW command
// line, a real spawn into the log files (output, environment, shell and direct forms, failure),
// the launch spec and result files, spawn_outside_job with a fake WMI, the identity wait, and on
// Windows a real WMI breakaway through `ex-native breakaway-launch`.
#include "lapilli/test/check.hpp"

#include "process/breakaway.hpp"
#include "process/identity.hpp"
#include "process/service_spawn.hpp"
#include "process/shell_run.hpp"
#include "support/test_support.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <chrono>
#include <filesystem>
#include <map>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#ifndef EXCUBITOR_EX_NATIVE_EXE
#define EXCUBITOR_EX_NATIVE_EXE ""
#endif

namespace pr = excubitor::process;
using excubitor::test::TempDir;
using namespace std::chrono_literals;

namespace {

std::string throws_message(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "(no throw)";
}

pr::EnvList current_env() {
    pr::EnvList env;
#ifdef _WIN32
    for (const char* name : {"SystemRoot", "ComSpec", "PATH", "PATHEXT", "TEMP", "TMP", "windir"}) {
        char buffer[32768];
        const DWORD length = GetEnvironmentVariableA(name, buffer, sizeof buffer);
        if (length > 0 && length < sizeof buffer) env.emplace_back(name, std::string(buffer, length));
    }
#else
    env.emplace_back("PATH", "/usr/local/bin:/usr/bin:/bin");
#endif
    return env;
}

/** Waits until the pid has exited (the process is not ours to wait on through a handle on POSIX). */
void wait_exit(long long pid) {
#ifdef _WIN32
    HANDLE handle = OpenProcess(SYNCHRONIZE, FALSE, static_cast<DWORD>(pid));
    if (handle != nullptr) {
        WaitForSingleObject(handle, 20000);
        CloseHandle(handle);
    }
#else
    for (int i = 0; i < 400; ++i) {
        int status = 0;
        const pid_t done = waitpid(static_cast<pid_t>(pid), &status, WNOHANG);
        if (done == static_cast<pid_t>(pid) || done < 0) return;
        std::this_thread::sleep_for(50ms);
    }
#endif
}

#ifdef _WIN32
void wait_alive_gone(long long pid) {
    for (int i = 0; i < 400 && pr::is_pid_alive(pid); ++i) std::this_thread::sleep_for(50ms);
}
#endif

std::string read_text(const std::string& path) {
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), 1 << 20);
    return read.status == lapilli::fs::ReadStatus::ok ? read.bytes : std::string();
}

} // namespace

LAPILLI_TEST("quote_windows_argument follows CommandLineToArgvW") {
    LAPILLI_CHECK_EQ(pr::quote_windows_argument(""), std::string("\"\""));
    LAPILLI_CHECK_EQ(pr::quote_windows_argument("plain"), std::string("plain"));
    LAPILLI_CHECK_EQ(pr::quote_windows_argument("C:\\a b\\c"), std::string("\"C:\\a b\\c\""));
    LAPILLI_CHECK_EQ(pr::quote_windows_argument("say \"hi\""), std::string("\"say \\\"hi\\\"\""));
    LAPILLI_CHECK_EQ(pr::quote_windows_argument("dir\\ x\\"), std::string("\"dir\\ x\\\\\""));
    LAPILLI_CHECK_EQ(pr::quote_windows_argument("a\\\"b"), std::string("\"a\\\\\\\"b\""));
    LAPILLI_CHECK_EQ(pr::quote_windows_argument("no\\space"), std::string("no\\space"));
}

LAPILLI_TEST("build_create_process_command: direct and shell forms") {
    pr::SpawnRequest direct;
    direct.command = "C:\\Program Files\\nodejs\\node.exe";
    direct.args = {"C:\\npm\\npm-cli.js", "run", "a b"};
    const auto plain = pr::build_create_process_command(direct);
#ifdef _WIN32
    LAPILLI_CHECK(plain.application_name == std::optional<std::string>(direct.command));
#endif
    LAPILLI_CHECK_EQ(plain.command_line, std::string("\"C:\\Program Files\\nodejs\\node.exe\" C:\\npm\\npm-cli.js run \"a b\""));

    pr::SpawnRequest shell;
    shell.command = "start.bat";
    shell.args = {"--x", "y z"};
    shell.shell = true;
    shell.env = {{"COMSPEC", "C:\\Windows\\system32\\cmd.exe"}};
    const auto via_shell = pr::build_create_process_command(shell);
#ifdef _WIN32
    LAPILLI_CHECK(via_shell.application_name == std::optional<std::string>("C:\\Windows\\system32\\cmd.exe"));
    LAPILLI_CHECK_EQ(via_shell.command_line, std::string("C:\\Windows\\system32\\cmd.exe /d /s /c \"start.bat --x y z\""));
#endif
    shell.env.clear();
    LAPILLI_CHECK_EQ(pr::build_create_process_command(shell).command_line, std::string("cmd.exe /d /s /c \"start.bat --x y z\""));
}

LAPILLI_TEST("sorted_environment orders names case-insensitively and keeps ties") {
    const auto sorted = pr::sorted_environment({{"b", "1"}, {"A", "2"}, {"a", "3"}, {"C", "4"}});
    LAPILLI_CHECK(sorted == (pr::EnvList{{"A", "2"}, {"a", "3"}, {"b", "1"}, {"C", "4"}}));
}

LAPILLI_TEST("spawn_service_process writes to the logs with the given environment") {
    TempDir dir;
    pr::SpawnRequest request;
    request.env = current_env();
    request.env.emplace_back("EX_SPAWN_TEST", "value-42");
    request.cwd = dir.str();
    request.stdout_path = dir.file("svc.out.log");
    request.stderr_path = dir.file("svc.err.log");
    request.shell = true;
#ifdef _WIN32
    request.command = "echo out %EX_SPAWN_TEST%&& echo err 1>&2";
#else
    request.command = "echo out $EX_SPAWN_TEST; echo err 1>&2";
#endif
    dir.write("svc.out.log", "before\n");
    const long long pid = pr::spawn_service_process(request);
    LAPILLI_CHECK(pid > 0);
    wait_exit(pid);
    const std::string out = read_text(request.stdout_path);
    LAPILLI_CHECK(out.rfind("before\n", 0) == 0); // appended, not truncated
    LAPILLI_CHECK(out.find("out value-42") != std::string::npos);
    LAPILLI_CHECK(read_text(request.stderr_path).find("err") != std::string::npos);
}

#ifndef _WIN32
LAPILLI_TEST("a service and a shell command get the standard streams and nothing else that is open here") {
    TempDir dir;
    const int here = open("/dev/null", O_RDONLY);
    LAPILLI_CHECK(here > 2);
    const std::string look = "if [ -e /dev/fd/" + std::to_string(here) + " ]; then echo kept; else echo left; fi";
    pr::SpawnRequest request;
    request.env = current_env();
    request.stdout_path = dir.file("svc.out.log");
    request.stderr_path = dir.file("svc.err.log");
    request.shell = true;
    request.command = look;
    wait_exit(pr::spawn_service_process(request));
    LAPILLI_CHECK_EQ(read_text(request.stdout_path), std::string("left\n"));
    LAPILLI_CHECK_EQ(pr::run_shell(look, dir.str(), std::chrono::seconds(10)).stdout_text, std::string("left\n"));
    close(here);
}
#endif

LAPILLI_TEST("spawn_service_process starts an executable directly and reports a missing one") {
    TempDir dir;
    pr::SpawnRequest request;
    request.env = current_env();
    request.stdout_path = dir.file("d.out.log");
    request.stderr_path = dir.file("d.err.log");
#ifdef _WIN32
    char system_root[MAX_PATH];
    GetEnvironmentVariableA("SystemRoot", system_root, MAX_PATH);
    request.command = std::string(system_root) + "\\System32\\cmd.exe";
    request.args = {"/d", "/c", "echo", "direct"};
#else
    request.command = "/bin/echo";
    request.args = {"direct"};
#endif
    const long long pid = pr::spawn_service_process(request);
    wait_exit(pid);
    LAPILLI_CHECK(read_text(request.stdout_path).find("direct") != std::string::npos);

    request.command = dir.file("missing-program.exe");
    request.args.clear();
    const std::string message = throws_message([&] { pr::spawn_service_process(request); });
#ifdef _WIN32
    LAPILLI_CHECK(message.rfind("CreateProcessW ", 0) == 0);
    LAPILLI_CHECK(message.find("(Win32 error 2)") != std::string::npos);
#else
    LAPILLI_CHECK(message.find("spawn ") == 0);
#endif
    request.stdout_path = dir.file("no-such-dir/x.log");
    LAPILLI_CHECK(throws_message([&] { pr::spawn_service_process(request); }).rfind("cannot open ", 0) == 0);
}

LAPILLI_TEST("the spawned process carries its identity for the wait") {
    TempDir dir;
    pr::SpawnRequest request;
    request.env = current_env();
    request.stdout_path = dir.file("w.out.log");
    request.stderr_path = dir.file("w.err.log");
    request.shell = true;
#ifdef _WIN32
    request.command = "ping -n 3 127.0.0.1 > nul";
#else
    request.command = "sleep 2";
#endif
    const auto before = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::system_clock::now().time_since_epoch())
                            .count();
    const long long pid = pr::spawn_service_process(request);
    pr::IdentityWaitOptions options;
    options.tolerance_ms = 30000;
    options.timeout = 5s;
    const auto outcome = pr::wait_for_identity(pid, before, options);
    LAPILLI_CHECK(outcome.result == pr::IdentityOutcome::Result::ok);
    LAPILLI_CHECK_EQ(outcome.identity.pid, pid);
    wait_exit(pid);
}

LAPILLI_TEST("wait_for_identity retries, then says exited or unreadable") {
    int calls = 0;
    pr::IdentityWaitOptions options;
    options.timeout = 1000ms;
    options.retry_interval = 1ms;
    options.sleep = [](std::chrono::milliseconds) {};
    options.probe = [&](long long) {
        ++calls;
        return calls < 3 ? pr::StartProbe{pr::StartProbe::Kind::unreadable, 0} : pr::StartProbe{pr::StartProbe::Kind::started_at, 1000};
    };
    LAPILLI_CHECK(pr::wait_for_identity(7, 1200, options).result == pr::IdentityOutcome::Result::ok);
    LAPILLI_CHECK_EQ(calls, 3);

    options.timeout = 0ms;
    options.probe = [](long long) { return pr::StartProbe{pr::StartProbe::Kind::exited, 0}; };
    LAPILLI_CHECK(pr::wait_for_identity(7, 1200, options).result == pr::IdentityOutcome::Result::exited);
    options.probe = [](long long) { return pr::StartProbe{pr::StartProbe::Kind::started_at, 900000}; };
    LAPILLI_CHECK(pr::wait_for_identity(7, 1200, options).result == pr::IdentityOutcome::Result::unreadable);
    LAPILLI_CHECK(pr::wait_for_identity(0, 1200, options).result == pr::IdentityOutcome::Result::unreadable);
}

LAPILLI_TEST("launch spec: round trip, Node's messages, the spec kept from the child") {
    pr::LaunchSpec spec{"node.exe", {"a", "b c"}, false, std::string("C:/w"), "C:/l/o.log", "C:/l/e.log", "C:/l/.r.json"};
    const std::string encoded = pr::encode_launch_spec(spec);
    const auto read = pr::read_launch_spec({{"PATH", "x"}, {"excubitor_breakaway_spec", "stale"}, {pr::kBreakawaySpecEnv, encoded}});
    LAPILLI_CHECK_EQ(read.spec.command, std::string("node.exe"));
    LAPILLI_CHECK(read.spec.args == (std::vector<std::string>{"a", "b c"}));
    LAPILLI_CHECK(read.spec.cwd == std::optional<std::string>("C:/w"));
    LAPILLI_CHECK_EQ(read.spec.result_path, std::string("C:/l/.r.json"));
    LAPILLI_CHECK(read.child_env == (pr::EnvList{{"PATH", "x"}}));

    LAPILLI_CHECK_EQ(throws_message([] { pr::read_launch_spec({{"PATH", "x"}}); }),
                     std::string("EXCUBITOR_BREAKAWAY_SPEC is not set; nothing to launch"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::parse_launch_spec("{"); }), std::string("breakaway launch spec is not valid JSON"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::parse_launch_spec("[]"); }), std::string("breakaway launch spec must be a JSON object"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::parse_launch_spec(R"({"args":[1],"shell":false})"); }),
                     std::string("breakaway launch spec args must be an array of strings"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::parse_launch_spec(R"({"args":[],"shell":"no"})"); }),
                     std::string("breakaway launch spec shell must be a boolean"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::parse_launch_spec(R"({"args":[],"shell":true,"command":"x"})"); }),
                     std::string("breakaway launch spec is missing stdoutPath"));
}

LAPILLI_TEST("launch results: written atomically, parsed with Node's messages") {
    TempDir dir;
    const std::string path = dir.file("r.json");
    pr::write_launch_result(path, 1234);
    LAPILLI_CHECK_EQ(read_text(path), std::string("{\"pid\":1234}"));
    LAPILLI_CHECK(!std::filesystem::exists(lapilli::fs::from_utf8(path + ".tmp")));
    LAPILLI_CHECK_EQ(pr::parse_launch_result(read_text(path)), 1234LL);
    LAPILLI_CHECK_EQ(throws_message([] { pr::parse_launch_result(R"({"error":"spawn failed: boom"})"); }),
                     std::string("breakaway launcher could not start the service: spawn failed: boom"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::parse_launch_result(R"({"pid":0})"); }),
                     std::string("breakaway launcher returned an invalid pid: 0"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::parse_launch_result(R"({})"); }),
                     std::string("breakaway launcher returned an invalid pid: undefined"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::parse_launch_result("[]"); }), std::string("breakaway launcher result must be a JSON object"));

    // launch_breakaway_child writes the pid, or the start's reason.
    pr::LaunchSpec spec{"x", {}, false, std::nullopt, dir.file("o.log"), dir.file("e.log"), dir.file("child.json")};
    LAPILLI_CHECK_EQ(pr::launch_breakaway_child(spec, {}, [](const pr::SpawnRequest&) { return 77LL; }), 0);
    LAPILLI_CHECK_EQ(read_text(spec.result_path), std::string("{\"pid\":77}"));
    std::filesystem::remove(lapilli::fs::from_utf8(spec.result_path));
    LAPILLI_CHECK_EQ(pr::launch_breakaway_child(spec, {}, [](const pr::SpawnRequest&) -> long long { throw pr::SpawnError("nope"); }), 1);
    LAPILLI_CHECK_EQ(read_text(spec.result_path), std::string("{\"error\":\"spawn failed: nope\"}"));
}

LAPILLI_TEST("quote_command_line_token quotes whitespace and refuses a double quote") {
    LAPILLI_CHECK_EQ(pr::quote_command_line_token("C:\\x\\ex-native.exe"), std::string("C:\\x\\ex-native.exe"));
    LAPILLI_CHECK_EQ(pr::quote_command_line_token("C:\\Program Files\\x.exe"), std::string("\"C:\\Program Files\\x.exe\""));
    LAPILLI_CHECK_EQ(pr::quote_command_line_token(""), std::string("\"\""));
    LAPILLI_CHECK(throws_message([] { pr::quote_command_line_token("a\"b"); }).find("double quote") != std::string::npos);
}

LAPILLI_TEST("spawn_outside_job with a fake WMI: the spec in the env, the result, the failures") {
    TempDir dir;
    pr::SpawnRequest request;
    request.command = "node.exe";
    request.args = {"server.js"};
    request.env = {{"PATH", "p"}, {"Excubitor_Breakaway_Spec", "catalog-value"}};
    request.stdout_path = dir.file("s.out.log");
    request.stderr_path = dir.file("s.err.log");

    std::string seen_command_line;
    pr::EnvList seen_env;
    pr::BreakawayDeps deps;
    deps.launcher_command_line = "launcher breakaway-launch";
    deps.sleep = [](std::chrono::milliseconds) {};
    deps.result_timeout = 0ms;
    deps.create = [&](const std::string& command_line, const std::optional<std::string>&, const pr::EnvList& env) {
        seen_command_line = command_line;
        seen_env = env;
        // The launcher's part, done in place.
        const auto read = pr::read_launch_spec(env);
        pr::write_launch_result(read.spec.result_path, 4321);
        return pr::WmiCreateResult{0, 99};
    };
    LAPILLI_CHECK_EQ(pr::spawn_outside_job(request, deps), 4321LL);
    LAPILLI_CHECK_EQ(seen_command_line, std::string("launcher breakaway-launch"));
    LAPILLI_CHECK_EQ(seen_env.size(), static_cast<std::size_t>(2));
    LAPILLI_CHECK_EQ(seen_env.at(0).first, std::string("PATH"));
    LAPILLI_CHECK_EQ(seen_env.at(1).first, std::string(pr::kBreakawaySpecEnv));
    // The result file is removed whatever happened.
    for (const auto& entry : std::filesystem::directory_iterator(lapilli::fs::from_utf8(dir.str()))) {
        LAPILLI_CHECK(entry.path().filename().string().rfind(".breakaway-", 0) != 0);
    }

    deps.create = [](const std::string&, const std::optional<std::string>&, const pr::EnvList&) { return pr::WmiCreateResult{2, 0}; };
    LAPILLI_CHECK_EQ(throws_message([&] { pr::spawn_outside_job(request, deps); }),
                     std::string("Win32_Process.Create failed with ReturnValue=2 (access denied)"));
    deps.create = [](const std::string&, const std::optional<std::string>&, const pr::EnvList&) { return pr::WmiCreateResult{0, 55}; };
    LAPILLI_CHECK_EQ(throws_message([&] { pr::spawn_outside_job(request, deps); }),
                     std::string("breakaway launcher (pid=55) did not report a pid within 0ms"));
}

#ifdef _WIN32
LAPILLI_TEST("spawn_outside_job through WMI and ex-native breakaway-launch starts the service outside the job") {
    const std::string launcher = EXCUBITOR_EX_NATIVE_EXE;
    LAPILLI_CHECK(!launcher.empty());
    TempDir dir;
    pr::SpawnRequest request;
    request.env = current_env();
    request.env.emplace_back("EX_BREAKAWAY_TEST", "outside");
    request.shell = true;
    request.command = "echo %EX_BREAKAWAY_TEST%&& ping -n 2 127.0.0.1 > nul";
    request.cwd = dir.str();
    request.stdout_path = dir.file("b.out.log");
    request.stderr_path = dir.file("b.err.log");
    pr::BreakawayDeps deps;
    deps.launcher_command_line = pr::quote_command_line_token(launcher) + " " + pr::kBreakawayLaunchCommand;

    // This test process joins a job of its own, as the supervisor sits in the Scheduled Task's.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    LAPILLI_CHECK(job != nullptr);
    LAPILLI_CHECK(AssignProcessToJobObject(job, GetCurrentProcess()));
    const auto in_job = [&](long long target) {
        HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(target));
        BOOL inside = TRUE;
        if (handle == nullptr || !IsProcessInJob(handle, job, &inside)) inside = TRUE;
        if (handle != nullptr) CloseHandle(handle);
        return inside == TRUE;
    };
    // A direct child stays in the job ...
    pr::SpawnRequest direct = request;
    direct.stdout_path = dir.file("direct.out.log");
    direct.stderr_path = dir.file("direct.err.log");
    const long long child = pr::spawn_service_process(direct);
    LAPILLI_CHECK(in_job(child));
    // ... the breakaway one does not.
    const long long pid = pr::spawn_outside_job(request, deps);
    LAPILLI_CHECK(pid > 0);
    LAPILLI_CHECK(!in_job(pid));
    wait_alive_gone(child);
    wait_alive_gone(pid);
    LAPILLI_CHECK(read_text(request.stdout_path).find("outside") != std::string::npos);
    // The spec never reaches the service.
    request.command = "set EXCUBITOR_BREAKAWAY_SPEC";
    const long long second = pr::spawn_outside_job(request, deps);
    wait_alive_gone(second);
    LAPILLI_CHECK(read_text(request.stdout_path).find("EXCUBITOR_BREAKAWAY_SPEC=") == std::string::npos);
}
#endif
