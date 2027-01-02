// Domain: service-startup
// Stage 3c-2a: the start-side building blocks. Executable resolution (Windows rules, fake files),
// the launch plan and hot-reload guard, the declared-port guard (fake listeners), the startup env
// check, the process log (rotation, lifecycle lines), the service build and the shell runner.
#include "lapilli/test/check.hpp"

#include "process/build.hpp"
#include "process/executable_resolver.hpp"
#include "process/launch_plan.hpp"
#include "process/port_guard.hpp"
#include "process/process_log.hpp"
#include "process/shell_run.hpp"
#include "process/startup_env.hpp"
#include "support/test_support.hpp"

#include <lapilli/json.hpp>

#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace pr = excubitor::process;
using excubitor::test::TempDir;
using lapilli::Json;
using namespace std::chrono_literals;

namespace {

Json service(const std::string& text) { return lapilli::json::parse(text); }

pr::ResolveOptions resolve_options(std::map<std::string, std::string> env, std::set<std::string> files) {
    pr::ResolveOptions options;
    options.cwd = "C:\\work\\svc";
    options.windows = true;
    options.env = [env](const std::string& key) -> std::optional<std::string> {
        const auto found = env.find(key);
        if (found == env.end()) return std::nullopt;
        return found->second;
    };
    options.is_file = [files](const std::string& path) { return files.count(path) > 0; };
    return options;
}

std::string throws_message(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "(no throw)";
}

} // namespace

LAPILLI_TEST("resolve_executable follows PATH and PATHEXT and sends .cmd through the shell") {
    const auto options = resolve_options({{"PATH", "C:\\tools;\"C:\\Program Files\\nodejs\""}, {"PATHEXT", ".EXE;.CMD"}},
                                         {"C:\\tools\\git.exe", "C:\\Program Files\\nodejs\\pnpm.cmd"});
    const auto git = pr::resolve_executable("git", options);
    LAPILLI_CHECK_EQ(git.command, std::string("C:\\tools\\git.exe"));
    LAPILLI_CHECK(!git.shell);
    const auto pnpm = pr::resolve_executable("pnpm", options);
    LAPILLI_CHECK_EQ(pnpm.command, std::string("pnpm"));
    LAPILLI_CHECK(pnpm.shell);
    const auto missing = pr::resolve_executable("nothing", options);
    LAPILLI_CHECK(missing.shell);
    LAPILLI_CHECK_EQ(missing.command, std::string("nothing"));
    // Outside Windows the command is used as it is.
    auto posix = options;
    posix.windows = false;
    LAPILLI_CHECK(!pr::resolve_executable("git", posix).shell);
}

LAPILLI_TEST("resolve_executable replaces the npm shim with node.exe and the bundled CLI") {
    const auto options = resolve_options({{"PATH", "C:\\nodejs"}, {"APPDATA", "C:\\Users\\u\\AppData\\Roaming"}},
                                         {"C:\\nodejs\\npm.cmd", "C:\\nodejs\\node.exe",
                                          "C:\\nodejs\\node_modules\\npm\\bin\\npm-cli.js"});
    const auto npm = pr::resolve_executable("npm", options);
    LAPILLI_CHECK_EQ(npm.command, std::string("C:\\nodejs\\node.exe"));
    LAPILLI_CHECK(!npm.shell);
    LAPILLI_CHECK(npm.prefix_args == std::vector<std::string>{"C:\\nodejs\\node_modules\\npm\\bin\\npm-cli.js"});
}

LAPILLI_TEST("split_command keeps quoted parts together and strips the quotes") {
    LAPILLI_CHECK(pr::split_command("node  dist/server.js --port 3000") ==
                  (std::vector<std::string>{"node", "dist/server.js", "--port", "3000"}));
    LAPILLI_CHECK(pr::split_command("\"C:\\Program Files\\x.exe\" a") ==
                  (std::vector<std::string>{"C:\\Program Files\\x.exe", "a"}));
    LAPILLI_CHECK(pr::split_command("") == std::vector<std::string>{""});
}

LAPILLI_TEST("dev-process.md: the first command of the first bash block") {
    LAPILLI_CHECK_EQ(pr::dev_process_command_from_text("# x\n```bash\n# c\n\nnode a.js\nother\n```\n", "/w"),
                     std::string("node a.js"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::dev_process_command_from_text("no block", "/w"); }),
                     std::string("dev-process.md in /w has no bash code block"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::dev_process_command_from_text("```sh\n# only\n```", "/w"); }),
                     std::string("dev-process.md in /w bash block has no command"));
}

LAPILLI_TEST("detect_hot_reload_command finds watch and dev-server commands, not plain starts") {
    LAPILLI_CHECK(pr::detect_hot_reload_command("npm run dev") == std::optional<std::string>("npm/pnpm/yarn/bun dev"));
    LAPILLI_CHECK(pr::detect_hot_reload_command("pnpm dev:server") == std::optional<std::string>("npm/pnpm/yarn/bun dev"));
    LAPILLI_CHECK(pr::detect_hot_reload_command("npx tsx watch src/server.ts") == std::optional<std::string>("tsx watch"));
    LAPILLI_CHECK(pr::detect_hot_reload_command("vite dev") == std::optional<std::string>("frontend dev server"));
    LAPILLI_CHECK(pr::detect_hot_reload_command("next  --port 3") == std::optional<std::string>("frontend dev server"));
    LAPILLI_CHECK(pr::detect_hot_reload_command("vite") == std::nullopt); // Node: `\s+` before `$` needs a space
    LAPILLI_CHECK(pr::detect_hot_reload_command("air") == std::optional<std::string>("air"));
    LAPILLI_CHECK(pr::detect_hot_reload_command("node --watch a.js") == std::optional<std::string>("node --watch"));
    LAPILLI_CHECK(pr::detect_hot_reload_command("REM npm run dev\r\nnode dist/server.js") == std::nullopt);
    LAPILLI_CHECK(pr::detect_hot_reload_command("npm run start") == std::nullopt);
    LAPILLI_CHECK(pr::detect_hot_reload_command("") == std::nullopt);
}

LAPILLI_TEST("assert_hot_reload_allowed refuses a watch command unless allowed") {
    const Json svc = service(R"({"code":"svc","runtime":"node"})");
    const pr::HotReloadSource source{pr::HotReloadSource::Kind::command, "npm run dev"};
    LAPILLI_CHECK_EQ(throws_message([&] { pr::assert_hot_reload_allowed(svc, source); }),
                     std::string("hot reload is disabled for service svc; command matches npm/pnpm/yarn/bun dev. Set "
                                 "allow_hot_reload: true in the owning repository's excubitor.catalog.yaml or use a "
                                 "non-watch start command."));
    pr::assert_hot_reload_allowed(service(R"({"code":"svc","allow_hot_reload":true})"), source);
    pr::assert_hot_reload_allowed(svc, source, true);

    TempDir dir;
    dir.write("start.bat", "@echo off\r\nrem npm run dev\r\nnode dist/server.js\r\n");
    pr::assert_hot_reload_allowed(svc, {pr::HotReloadSource::Kind::start_script, dir.file("start.bat")});
    dir.write("watch.bat", "@echo off\r\nnpx tsx watch src/a.ts\r\n");
    LAPILLI_CHECK(throws_message([&] {
                      pr::assert_hot_reload_allowed(svc, {pr::HotReloadSource::Kind::start_script, dir.file("watch.bat")});
                  }).find("start_script matches tsx watch") != std::string::npos);
    LAPILLI_CHECK(throws_message([&] {
                      pr::assert_hot_reload_allowed(svc, {pr::HotReloadSource::Kind::start_script, dir.file("none.bat")});
                  }).find("uninspectable start_script") != std::string::npos);
}

LAPILLI_TEST("plan_launch: start_script, app exec, node command and the errors") {
    {
        const auto plan = pr::plan_launch(service(R"({"code":"a","runtime":"node","start_script":"C:/w/start.bat","command":"node x"})"));
        LAPILLI_CHECK_EQ(plan.command, std::string("C:/w/start.bat"));
        LAPILLI_CHECK(plan.args.empty());
        LAPILLI_CHECK(plan.hot_reload.kind == pr::HotReloadSource::Kind::start_script);
        LAPILLI_CHECK(plan.cwd.has_value());
    }
    {
        const auto plan = pr::plan_launch(service(R"({"code":"b","runtime":"app","exec":"C:/w/app.exe","exec_args":["--x","1"]})"));
        LAPILLI_CHECK_EQ(plan.command, std::string("C:/w/app.exe"));
        LAPILLI_CHECK(plan.args == (std::vector<std::string>{"--x", "1"}));
        LAPILLI_CHECK_EQ(plan.hot_reload.text, std::string("C:/w/app.exe --x 1"));
    }
    {
        const auto plan = pr::plan_launch(service(R"({"code":"c","runtime":"node","cwd":"C:/w","command":"node dist/a.js --p 1"})"));
        LAPILLI_CHECK_EQ(plan.command, std::string("node"));
        LAPILLI_CHECK(plan.args == (std::vector<std::string>{"dist/a.js", "--p", "1"}));
        LAPILLI_CHECK(plan.cwd == std::optional<std::string>("C:/w"));
    }
    LAPILLI_CHECK_EQ(throws_message([] { pr::plan_launch(service(R"({"code":"d","runtime":"node","command":"x"})")); }),
                     std::string("service d has no cwd"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::plan_launch(service(R"({"code":"e","runtime":"node","cwd":"C:/w"})")); }),
                     std::string("service e has no command"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::plan_launch(service(R"({"code":"f","runtime":"app"})")); }),
                     std::string("service f has no exec"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::plan_launch(service(R"({"code":"g","runtime":"docker"})")); }),
                     std::string("spawnService: unsupported runtime docker"));
}

LAPILLI_TEST("clear_declared_port: free, managed, reclaimed and still held") {
    std::vector<std::vector<pr::PortListener>> rounds;
    std::vector<long long> killed;
    std::vector<std::string> warnings;
    pr::PortGuardDeps deps;
    deps.kill = [&](long long pid) { killed.push_back(pid); };
    deps.listeners = [&]() {
        auto current = rounds.front();
        if (rounds.size() > 1) rounds.erase(rounds.begin());
        return current;
    };
    deps.sleep = [](std::chrono::milliseconds) {};
    deps.warn = [&](const std::string& message) { warnings.push_back(message); };
    const auto held = [](int port, std::vector<long long> pids) {
        pr::PortListener listener;
        listener.port = port;
        listener.pids = std::move(pids);
        return std::vector<pr::PortListener>{listener};
    };

    LAPILLI_CHECK(pr::clear_declared_port("svc", std::nullopt, std::nullopt, deps).kind == pr::PortGuardResult::Kind::free);
    rounds = {held(4000, {11})};
    LAPILLI_CHECK(pr::clear_declared_port("svc", 3000, std::nullopt, deps).kind == pr::PortGuardResult::Kind::free);
    {
        const auto result = pr::clear_declared_port("svc", 4000, 11, deps);
        LAPILLI_CHECK(result.kind == pr::PortGuardResult::Kind::managed);
        LAPILLI_CHECK_EQ(result.pid, 11LL);
        LAPILLI_CHECK(killed.empty());
    }
    rounds = {held(4000, {21, 22}), held(4000, {22}), {}};
    {
        const auto result = pr::clear_declared_port("svc", 4000, std::nullopt, deps);
        LAPILLI_CHECK(result.kind == pr::PortGuardResult::Kind::reclaimed);
        LAPILLI_CHECK(killed == (std::vector<long long>{21, 22}));
        LAPILLI_CHECK(result.stopped_pids == (std::vector<long long>{21, 22}));
        LAPILLI_CHECK(!warnings.empty());
    }
    rounds = {held(4000, {31})};
    deps.timeout = 0ms;
    LAPILLI_CHECK_EQ(throws_message([&] { pr::clear_declared_port("svc", 4000, std::nullopt, deps); }),
                     std::string("service svc: port 4000 is still held by pid 31 after stopping it"));
}

LAPILLI_TEST("startup env: required keys from every source, blank counts as missing") {
    const Json svc = service(R"({"code":"svc","required_env":["A"," B ",""],
        "requires_secret":[{"keys":["C","A"]}],
        "cernere_launch_credentials":{"issuer_client_id_env":"ID","issuer_client_secret_env":"SECRET"}})");
    const Json infisical = service(R"({"required_env":["D"],"include":["E"]})");
    LAPILLI_CHECK(pr::required_env_keys(svc, infisical) == (std::vector<std::string>{"A", "B", "D", "C", "ID", "SECRET"}));
    const std::map<std::string, std::string> values{{"A", "1"}, {"B", "  "}, {"D", "x"}, {"C", "y"}, {"ID", "i"}};
    const auto env = [&](const std::string& key) -> std::optional<std::string> {
        const auto found = values.find(key);
        if (found == values.end()) return std::nullopt;
        return found->second;
    };
    LAPILLI_CHECK_EQ(throws_message([&] { pr::assert_startup_env(svc, infisical, env); }),
                     std::string("service svc missing required env: B, SECRET"));
    pr::assert_startup_env(service(R"({"code":"none"})"), std::nullopt, env);
}

LAPILLI_TEST("process log: paths, size limit and rotation at open") {
    TempDir dir;
    pr::ProcessLogConfig config;
    config.cwd = dir.str();
    config.dir_env = dir.file("logs");
    config.max_mb_env = "0.0001"; // 104 bytes
    LAPILLI_CHECK_EQ(pr::max_log_bytes(config), static_cast<std::uint64_t>(104));
    pr::ProcessLogConfig defaults;
    defaults.max_mb_env = "abc";
    LAPILLI_CHECK_EQ(pr::max_log_bytes(defaults), static_cast<std::uint64_t>(32) * 1024 * 1024);

    auto paths = pr::ensure_process_log_paths(config, "svc");
    LAPILLI_CHECK(paths.stdout_path.find("svc.out.log") != std::string::npos);
    LAPILLI_CHECK(paths.stderr_path.find("svc.err.log") != std::string::npos);
    dir.write("logs/svc.out.log", std::string(200, 'x'));
    dir.write("logs/svc.err.log", "small");
    paths = pr::ensure_process_log_paths(config, "svc");
    LAPILLI_CHECK(std::filesystem::exists(lapilli::fs::from_utf8(dir.file("logs/svc.out.log.1"))));
    LAPILLI_CHECK(!std::filesystem::exists(lapilli::fs::from_utf8(dir.file("logs/svc.out.log"))));
    LAPILLI_CHECK(std::filesystem::exists(lapilli::fs::from_utf8(dir.file("logs/svc.err.log"))));
    LAPILLI_CHECK(!std::filesystem::exists(lapilli::fs::from_utf8(dir.file("logs/svc.err.log.1"))));

    std::vector<std::string> warnings;
    config.warn = [&](const std::string& message) { warnings.push_back(message); };
    pr::ensure_process_log_paths(config, "../escape");
    LAPILLI_CHECK(!warnings.empty());
}

LAPILLI_TEST("lifecycle events are formatted as Node writes them") {
    const std::string now = "2026-12-14T01:02:03.004Z";
    pr::LifecycleEvent start;
    start.kind = pr::LifecycleEvent::Kind::build_start;
    start.reason = "manual-start";
    start.command = "npm run build";
    start.cwd = "C:\\w";
    auto formatted = pr::format_lifecycle_event(start, now);
    LAPILLI_CHECK_EQ(formatted.channel, std::string("stdout"));
    LAPILLI_CHECK_EQ(formatted.lines.at(0), std::string("[excubitor] 2026-12-14T01:02:03.004Z build start reason=manual-start "
                                                        "command=\"npm run build\" cwd=\"C:\\\\w\""));

    pr::LifecycleEvent failed;
    failed.kind = pr::LifecycleEvent::Kind::build_failed;
    failed.reason = "auto-restart";
    failed.command = "make";
    failed.output = "  line1\r\nline2  ";
    formatted = pr::format_lifecycle_event(failed, now);
    LAPILLI_CHECK_EQ(formatted.channel, std::string("stderr"));
    LAPILLI_CHECK(formatted.lines == (std::vector<std::string>{
                                         "[excubitor] 2026-12-14T01:02:03.004Z [excubitor-start-failure] build failed "
                                         "reason=auto-restart exit=null command=\"make\"",
                                         "[excubitor]   line1", "[excubitor]   line2"}));

    pr::LifecycleEvent run;
    run.kind = pr::LifecycleEvent::Kind::start;
    run.command = "node";
    run.version = "1.2.3";
    run.restart_count = 2;
    run.strategy = "job-breakaway";
    formatted = pr::format_lifecycle_event(run, now);
    LAPILLI_CHECK_EQ(formatted.lines.at(0),
                     std::string("[excubitor] 2026-12-14T01:02:03.004Z ===== start strategy=job-breakaway restart=2 version=1.2.3"));
    LAPILLI_CHECK_EQ(formatted.lines.at(1), std::string("[excubitor] 2026-12-14T01:02:03.004Z command=\"node\" cwd=\"(default)\""));

    pr::LifecycleEvent spawned;
    spawned.kind = pr::LifecycleEvent::Kind::spawned;
    spawned.strategy = "child";
    LAPILLI_CHECK_EQ(pr::format_lifecycle_event(spawned, now).lines.at(0),
                     std::string("[excubitor] 2026-12-14T01:02:03.004Z spawned pid=? strategy=child"));

    pr::LifecycleEvent start_failed;
    start_failed.kind = pr::LifecycleEvent::Kind::start_failed;
    start_failed.message = "boom\nstack";
    start_failed.retained_pid = 7;
    formatted = pr::format_lifecycle_event(start_failed, now);
    LAPILLI_CHECK(formatted.lines == (std::vector<std::string>{
                                         "[excubitor] 2026-12-14T01:02:03.004Z [excubitor-start-failure] start failed (pid 7 "
                                         "may still be running): boom",
                                         "[excubitor]   stack"}));

    // A long detail keeps its last 2000 units behind an ellipsis.
    failed.output = std::string(2500, 'a') + "END";
    formatted = pr::format_lifecycle_event(failed, now);
    LAPILLI_CHECK_EQ(formatted.lines.at(1).size(), std::string("[excubitor]   ").size() + 3 + 2000);
    LAPILLI_CHECK(formatted.lines.at(1).find("\xE2\x80\xA6") == std::string("[excubitor]   ").size());

    TempDir dir;
    pr::ProcessLogConfig config;
    config.cwd = dir.str();
    config.dir_env = dir.str();
    pr::append_lifecycle_event(config, "svc", spawned);
    LAPILLI_CHECK(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(dir.file("svc.out.log")), 1 << 20).find("spawned pid=?") !=
                  std::string::npos);
}

LAPILLI_TEST("run_service_build: skipped, the cwd fallbacks and the failure record") {
    std::vector<std::string> recorded;
    std::string ran_cwd;
    pr::BuildDeps deps;
    deps.process_cwd = "C:/here";
    deps.record = [&](const std::string& code, const pr::LifecycleEvent& event) {
        recorded.push_back(code + ":" + (event.kind == pr::LifecycleEvent::Kind::build_start ? "start" : "failed") + ":" +
                           event.output);
    };
    deps.run = [&](const std::string&, const std::string& cwd, std::chrono::milliseconds timeout) {
        ran_cwd = cwd;
        LAPILLI_CHECK(timeout == pr::kServiceBuildTimeout);
        pr::ShellResult result;
        result.code = 2;
        result.stdout_text = "out";
        return result;
    };

    const auto skipped = pr::run_service_build(service(R"({"code":"a"})"), "manual-start", deps);
    LAPILLI_CHECK(skipped.skipped);
    LAPILLI_CHECK(skipped.result.ok);
    LAPILLI_CHECK_EQ(skipped.command, std::string("(no build_command)"));
    LAPILLI_CHECK(recorded.empty());

    const auto failed = pr::run_service_build(service(R"({"code":"a","build_command":"make","exec":"C:/w/bin/app.exe"})"),
                                              "manual-start", deps);
    LAPILLI_CHECK(!failed.skipped);
    LAPILLI_CHECK(!failed.result.ok);
    LAPILLI_CHECK(recorded == (std::vector<std::string>{"a:start:", "a:failed:out"}));
    // path.dirname keeps the separators it was given.
    LAPILLI_CHECK_EQ(ran_cwd, std::string("C:/w/bin"));
    LAPILLI_CHECK_EQ(pr::build_cwd(service(R"({"cwd":"C:/c","start_script":"C:/s/x.bat"})"), "C:/here"), std::string("C:/c"));
    LAPILLI_CHECK_EQ(pr::build_cwd(service(R"({"start_script":"C:/s/x.bat"})"), "C:/here"), std::string("C:/s"));
    LAPILLI_CHECK_EQ(pr::build_cwd(service(R"({"cwd":""})"), "C:/here"), std::string("C:/here"));
}

LAPILLI_TEST("windows_shell_command_line quotes as Node's shell spawn") {
    LAPILLI_CHECK_EQ(pr::windows_shell_command_line("C:\\WINDOWS\\system32\\cmd.exe", "npm run build"),
                     std::string("C:\\WINDOWS\\system32\\cmd.exe /d /s /c \"npm run build\""));
    LAPILLI_CHECK_EQ(pr::windows_shell_command_line("C:\\My Tools\\cmd.exe", "a \"b\""),
                     std::string("\"C:\\My Tools\\cmd.exe\" /d /s /c \"a \"b\"\""));
}

LAPILLI_TEST("run_shell captures output and the exit code, and stops at the deadline") {
    TempDir dir;
    const auto ok = pr::run_shell("echo hello&& echo oops 1>&2", dir.str(), 30s);
    LAPILLI_CHECK(ok.ok);
    LAPILLI_CHECK(ok.code == std::optional<long long>(0));
    LAPILLI_CHECK(ok.stdout_text.find("hello") != std::string::npos);
    LAPILLI_CHECK(ok.stderr_text.find("oops") != std::string::npos);

    const auto failed = pr::run_shell("exit 3", dir.str(), 30s);
    LAPILLI_CHECK(!failed.ok);
    LAPILLI_CHECK(failed.code == std::optional<long long>(3));

#ifdef _WIN32
    const std::string slow = "ping -n 30 127.0.0.1 > nul";
#else
    const std::string slow = "sleep 30";
#endif
    const auto started = std::chrono::steady_clock::now();
    const auto timed_out = pr::run_shell(slow, dir.str(), 500ms);
    LAPILLI_CHECK(!timed_out.ok);
    LAPILLI_CHECK(!timed_out.code.has_value());
    LAPILLI_CHECK(timed_out.stderr_text.size() >= 10 &&
                  timed_out.stderr_text.substr(timed_out.stderr_text.size() - 10) == "\n[timeout]");
    LAPILLI_CHECK(std::chrono::steady_clock::now() - started < 15s);
}

#ifdef __linux__
LAPILLI_TEST("a timed-out build cannot leave a background writer in the next build") {
    TempDir dir;
    const auto result = pr::run_shell("(echo ready > started && sleep 1 && echo late > finished) & wait", dir.str(), 500ms);
    LAPILLI_CHECK(result.timed_out);
    LAPILLI_CHECK(std::filesystem::exists(dir.file("started")));
    std::this_thread::sleep_for(800ms);
    LAPILLI_CHECK(!std::filesystem::exists(dir.file("finished")));
}
#endif
