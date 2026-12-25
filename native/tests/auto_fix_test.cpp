// Domain: auto-fix
// Stage 6c: Claude Code on an error task and the crashes handed to Concordia (src/auto_fix/*.test.ts). Whole runs beside the
// Node backend, with git and made-up CLIs, are in native/tests/parity/auto-fix-parity.mjs.
#include "auto_fix/concordia_dispatch.hpp"
#include "auto_fix/repair_runner.hpp"
#include "db/excubitor_schema.hpp"
#include "support/test_support.hpp"

#include <lapilli/test/check.hpp>

#include <algorithm>
#include <memory>
#include <stdexcept>
#include <utility>

using namespace excubitor;
using namespace excubitor::auto_fix;
namespace json = lapilli::json;
using lapilli::Json;

namespace {

struct Tasks {
    test::TempDir dir;
    test::FakeEnv env;
    std::unique_ptr<db::SharedDatabase> database;
    long long now = 1767312010000;
    Json logged = Json::array();

    Tasks() {
        {
            db::Database created(dir.file("excubitor.sqlite"), true);
            db::ensure_excubitor_schema(created);
        }
        database = std::make_unique<db::SharedDatabase>(dir.file("excubitor.sqlite"));
        for (const char* code : {"anatomia", "web"}) {
            database->with([code](db::Database& db) {
                db.run("INSERT INTO services (id, code, name, catalog_snapshot) VALUES (?1, ?1, ?1, '{}')", {std::string(code)});
                db.run("INSERT INTO service_instances (id, service_id) VALUES (?1, ?1)", {std::string(code)});
            });
        }
    }

    void add(const std::string& id, const std::string& code, const std::string& severity, const std::string& summary, const std::string& excerpt = "", long long age = 0) {
        database->with([&](db::Database& db) {
            db.run("INSERT INTO error_tasks (id, service_instance_id, severity, summary, log_excerpt, first_seen_at, last_seen_at) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?6)",
                   {id, code, severity, summary, excerpt, static_cast<std::int64_t>(now - age)});
        });
    }
    Json row(const std::string& sql) {
        const Json rows = database->with([&](db::Database& db) { return db.objects(sql); });
        return rows.empty() ? Json(nullptr) : rows[0];
    }
    Json task(const std::string& id) { return row("SELECT * FROM error_tasks WHERE id = '" + id + "'"); }
    std::function<void(int, const std::string&, const Json&)> log() {
        return [this](int, const std::string& message, const Json&) { logged.push_back(message); };
    }
};

const Json& catalog() {
    static const Json kCatalog = json::parse(R"({"services":[{"code":"anatomia","name":"Anatomia","cwd":" /site/Anatomia "},{"code":"web","name":"Web"}]})");
    return kCatalog;
}

struct Concordia : Tasks {
    std::vector<std::string> asked;
    std::string runs = R"({"runs":[]})";
    int status = 200;
    std::string invoked = R"({"run":{"id":"r1"}})";
    ConcordiaDispatcher dispatcher{{database.get(), &env,
                                    [this](const lapilli::http::ClientRequest& request) {
                                        asked.push_back(request.method + " " + request.url);
                                        lapilli::http::ClientResponse response;
                                        const bool listing = request.method == "GET";
                                        response.status = listing ? 200 : status;
                                        response.body = listing ? runs : invoked;
                                        return response;
                                    },
                                    [this] { return now; }, log()}};
    int tick() {
        asked.clear();
        return dispatcher.retry_pending(catalog());
    }
};

Problem problem_of(const char* service) {
    Problem problem;
    problem.error_task_id = "t1";
    problem.service = json::parse(service);
    problem.triggered_by = "manual";
    problem.summary = "it broke";
    problem.log_excerpt = "the log";
    return problem;
}

/** git and Claude that answer from a list. */
struct Runs : Tasks {
    std::vector<std::string> commands;
    std::string status;
    std::string committed;
    CliRun cli{0, "said", ""};
    std::function<void()> while_running = [] {};
    bool healthy = true;
    int id = 0;
    RepairRunner runner{make()};

    Runs() { add("t1", "web", "error", "it broke"); }

    RunnerDeps make() {
        RunnerDeps deps;
        deps.database = database.get();
        deps.exec = [this](const std::string& command, const std::vector<std::string>& args, const std::string& cwd, std::chrono::milliseconds, bool) {
            std::string line = command;
            for (const auto& arg : args) line += " " + arg.substr(0, arg.find('\n'));
            commands.push_back(line);
            process::ExecResult result{true, 0, "", ""};
            if (cwd != "/site/web") return process::ExecResult{false, 128, "", "fatal: elsewhere\n"};
            if (args[0] == "status") result.stdout_text = status;
            if (args[0] == "rev-parse") result.stdout_text = "abc\n";
            if (args[0] == "diff") result.stdout_text = committed;
            if (command == "gh") result.stdout_text = "made\nhttps://example.invalid/pull/1\n";
            return result;
        };
        deps.claude = [this](const std::string&, const std::string&) {
            while_running();
            return cli;
        };
        deps.restart = [](const std::string&) { return Json{{"ok", true}}; };
        deps.healthy = [this](const std::string&) { return healthy; };
        deps.sleep = [this](std::chrono::milliseconds pause) {
            now += pause.count();
            return true;
        };
        deps.now_ms = [this] { return now; };
        deps.new_id = [this] { return "1234567" + std::to_string(++id) + "-run"; };
        deps.log = log();
        return deps;
    }
    Json last() { return row("SELECT * FROM auto_fix_runs ORDER BY rowid DESC LIMIT 1"); }
};

constexpr const char* kWeb = R"({"code":"web","name":"Web","cwd":"/site/web","auto_fix":{"enabled":true},"health":{"url":"http://127.0.0.1:1/ok"}})";

std::string refusal(const std::function<void()>& work) {
    try {
        work();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "";
}

} // namespace

LAPILLI_TEST("the changed files are read from git's own list, whatever their names") {
    const std::string status("?? new dir/.env\0R  to.txt\0from.txt\0 M caf\xc3\xa9.pem\0", 47);
    const auto paths = status_paths(status);
    LAPILLI_CHECK_EQ(paths.size(), std::size_t{3});
    LAPILLI_CHECK_EQ(paths[0], std::string("new dir/.env"));
    LAPILLI_CHECK_EQ(paths[1], std::string("to.txt"));
    LAPILLI_CHECK_EQ(unsafe_files(paths).size(), std::size_t{2});
}

LAPILLI_TEST("secrets and backups are kept out, ordinary files are not") {
    for (const char* name : {".env", "a/.ENV.local", "x.bak", "x.bak.1", "y.orig", "z.backup", "a.before-smoke", "dir/file~", "k.pem", "k.key", "k.p12", "credentials", "a/credential.json", "secrets.yaml", "Secret"}) {
        LAPILLI_CHECK_EQ(unsafe_files({name}).size(), std::size_t{1});
    }
    for (const char* name : {"env.ts", ".envrc", "src/secrets/store.ts", "keys.md", "monkey", "credentials.md", "a.bakery"}) {
        LAPILLI_CHECK_EQ(unsafe_files({name}).size(), std::size_t{0});
    }
}

LAPILLI_TEST("a crash is asked of Concordia once") {
    Concordia test;
    test.add("t1", "anatomia", "fatal", "restart limit reached");
    test.add("t2", "web", "fatal", "restart limit reached");
    test.add("t3", "anatomia", "error", "crashed");
    LAPILLI_CHECK_EQ(test.tick(), 1);
    LAPILLI_CHECK_EQ(test.asked.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(test.asked[0], std::string("GET http://127.0.0.1:11111/v1/delegation/runs?limit=500"));
    LAPILLI_CHECK_EQ(test.asked[1], std::string("POST http://127.0.0.1:11111/v1/delegation/invoke"));
    const Json task = test.task("t1");
    LAPILLI_CHECK_EQ(task["auto_fix_state"].get<std::string>(), std::string("delegated_concordia"));
    LAPILLI_CHECK_EQ(task["auto_fix_run_id"].get<std::string>(), std::string("r1"));
    LAPILLI_CHECK_EQ(task["issue_dispatch_attempts"].get<int>(), 1);
    LAPILLI_CHECK_EQ(test.tick(), 0);
    LAPILLI_CHECK(test.asked.empty());
}

LAPILLI_TEST("a refusal is tried again later, and later each time, without filling the note") {
    Concordia test;
    test.status = 503;
    test.invoked = "busy";
    test.add("t1", "anatomia", "fatal", "x");
    long long wait = 10'000;
    for (int attempt = 1; attempt <= 7; ++attempt) {
        LAPILLI_CHECK_EQ(test.tick(), 0);
        LAPILLI_CHECK_EQ(test.asked.size(), std::size_t{2});
        const Json task = test.task("t1");
        LAPILLI_CHECK_EQ(task["issue_dispatch_attempts"].get<int>(), attempt);
        LAPILLI_CHECK_EQ(task["issue_dispatch_next_at"].get<long long>() - test.now, wait);
        test.now += wait - 1;
        (void)test.tick();
        LAPILLI_CHECK(test.asked.empty());
        test.now += 1;
        wait = std::min<long long>(300'000, wait * 2);
    }
    // Concordia away: one line, however long.
    test.runs = "nothing";
    std::size_t length = 0;
    for (int i = 0; i < 3; ++i) {
        (void)test.tick();
        LAPILLI_CHECK_EQ(test.asked.size(), std::size_t{1});
        const std::size_t now_long = test.task("t1")["note"].get<std::string>().size();
        LAPILLI_CHECK(i == 0 || now_long == length);
        length = now_long;
        test.now += 300'000;
    }
    // The answer had been lost: it has the task already.
    test.runs = R"({"runs":[{"id":"r9","triggered_by":"excubitor:error-task:t1"}]})";
    LAPILLI_CHECK_EQ(test.tick(), 1);
    LAPILLI_CHECK_EQ(test.asked.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(test.task("t1")["auto_fix_run_id"].get<std::string>(), std::string("r9"));
}

LAPILLI_TEST("switched off, Concordia is left alone") {
    Concordia test;
    test.env.set("EXCUBITOR_CONCORDIA_CRASH_WORKFLOW", "0");
    test.add("t1", "anatomia", "fatal", "x");
    LAPILLI_CHECK_EQ(test.tick(), 0);
    LAPILLI_CHECK(test.asked.empty());
    LAPILLI_CHECK(test.task("t1")["auto_fix_state"].is_null());
}

LAPILLI_TEST("what is asked for names the repository, the branch and the log") {
    test::FakeEnv env;
    env.set("EXCUBITOR_CONCORDIA_CRASH_SPAWN", "0");
    Crash crash{"0123456789", catalog()["services"][0], "fatal", " summary ", ""};
    const Json body = invoke_body(crash, env);
    LAPILLI_CHECK_EQ(body["cwd"].get<std::string>(), std::string("/site/Anatomia"));
    LAPILLI_CHECK_EQ(body["branch"].get<std::string>(), std::string("fix/anatomia-crash-01234567"));
    LAPILLI_CHECK_EQ(body["spawn"].get<bool>(), false);
    LAPILLI_CHECK(body["args"]["reproduce_steps"].get<std::string>().find("(no excerpt)") != std::string::npos);
    crash.service = catalog()["services"][1];
    LAPILLI_CHECK(!refusal([&] { (void)invoke_body(crash, env); }).empty());
}

LAPILLI_TEST("a repair commits, publishes, restarts and closes the task") {
    Runs test;
    test.while_running = [&test] { test.status = " M a.txt"; };
    const auto end = test.runner.fix(problem_of(kWeb));
    LAPILLI_CHECK_EQ(end.state, std::string("succeeded"));
    const Json run = test.last();
    LAPILLI_CHECK_EQ(run["branch"].get<std::string>(), std::string("excubitor/auto-fix/12345671"));
    LAPILLI_CHECK_EQ(run["pr_url"].get<std::string>(), std::string("https://example.invalid/pull/1"));
    LAPILLI_CHECK_EQ(run["verify_result"].get<std::string>(), std::string("ok"));
    LAPILLI_CHECK_EQ(test.task("t1")["state"].get<std::string>(), std::string("resolved"));
    LAPILLI_CHECK(std::find(test.commands.begin(), test.commands.end(), "git push -u origin excubitor/auto-fix/12345671") != test.commands.end());
}

LAPILLI_TEST("a checkout with uncommitted changes is left as it is") {
    Runs test;
    bool ran = false;
    test.while_running = [&ran] { ran = true; };
    test.status = "?? mine.txt\n";
    bool dirty = false;
    try {
        (void)test.runner.fix(problem_of(kWeb));
    } catch (const CheckoutDirty&) {
        dirty = true;
    }
    LAPILLI_CHECK(dirty);
    LAPILLI_CHECK(!ran);
    LAPILLI_CHECK(test.commands == (std::vector<std::string>{"git rev-parse HEAD", "git status --porcelain"}));
    LAPILLI_CHECK_EQ(test.row("SELECT COUNT(*) AS n FROM auto_fix_runs")["n"].get<int>(), 0);
    LAPILLI_CHECK(test.task("t1")["auto_fix_state"].is_null());
    // The refusal gave its place back.
    test.status.clear();
    LAPILLI_CHECK_EQ(test.runner.fix(problem_of(kWeb)).state, std::string("succeeded"));
    // Without git's word nothing is touched either.
    ran = false;
    LAPILLI_CHECK_EQ(test.runner.fix(problem_of(R"({"code":"web","cwd":"/elsewhere","auto_fix":{"enabled":true}})")).state, std::string("failed"));
    LAPILLI_CHECK(!ran);
}

LAPILLI_TEST("the runs an earlier process left are ended as failed, the others stay") {
    Runs test;
    (void)test.runner.fix(problem_of(kWeb));
    test.database->with([](db::Database& db) {
        for (const char* state : {"running", "fixed", "verifying"}) {
            db.run("INSERT INTO auto_fix_runs (id, error_task_id, service_code, agent, state, action_type, triggered_by, started_at) "
                   "VALUES (?1, 't1', 'web', 'claude-code', ?1, 'fix', 'manual', 1)", {std::string(state)});
        }
        db.run("UPDATE error_tasks SET auto_fix_state = 'running', auto_fix_run_id = 'verifying' WHERE id = 't1'");
    });
    LAPILLI_CHECK_EQ(test.runner.end_interrupted(), 3);
    LAPILLI_CHECK_EQ(test.row("SELECT COUNT(*) AS n FROM auto_fix_runs WHERE state = 'failed' AND finished_at IS NOT NULL AND error_message LIKE 'interrupted%'")["n"].get<int>(), 3);
    LAPILLI_CHECK_EQ(test.row("SELECT COUNT(*) AS n FROM auto_fix_runs WHERE state = 'succeeded'")["n"].get<int>(), 1);
    LAPILLI_CHECK_EQ(test.task("t1")["auto_fix_state"].get<std::string>(), std::string("failed"));
    LAPILLI_CHECK_EQ(test.runner.end_interrupted(), 0);
}

LAPILLI_TEST("nothing with a secret in it is published") {
    for (const bool in_commit : {false, true}) {
        Runs test;
        const std::string name = in_commit ? "deep/server.key" : "?? new/.env";
        test.while_running = [&] { (in_commit ? test.committed : test.status) = name + std::string(1, '\0'); };
        LAPILLI_CHECK_EQ(test.runner.fix(problem_of(kWeb)).state, std::string("failed"));
        LAPILLI_CHECK_EQ(test.task("t1")["auto_fix_state"].get<std::string>(), std::string("awaiting_human"));
        for (const auto& command : test.commands) LAPILLI_CHECK(command.find("push") == std::string::npos && command.find("commit") == std::string::npos);
    }
}

LAPILLI_TEST("a service that does not answer in ninety seconds is not repaired") {
    Runs test;
    test.healthy = false;
    const long long before = test.now;
    LAPILLI_CHECK_EQ(test.runner.fix(problem_of(kWeb)).state, std::string("failed"));
    LAPILLI_CHECK_EQ(test.last()["verify_result"].get<std::string>(), std::string("health_failed"));
    LAPILLI_CHECK_EQ(test.now - before, 90'000LL);
}

LAPILLI_TEST("an investigation keeps the note about what it changed") {
    Runs test;
    test.status = " M mine.txt";
    LAPILLI_CHECK_EQ(test.runner.investigate(problem_of(kWeb)).state, std::string("succeeded"));
    LAPILLI_CHECK_EQ(test.last()["stderr_tail"].get<std::string>(), std::string());
    test.while_running = [&test] { test.status += "\n?? its.txt"; };
    LAPILLI_CHECK_EQ(test.runner.investigate(problem_of(kWeb)).state, std::string("succeeded"));
    LAPILLI_CHECK(test.last()["stderr_tail"].get<std::string>().find("its.txt") != std::string::npos);
    LAPILLI_CHECK(test.task("t1")["auto_fix_state"].is_null());
}

LAPILLI_TEST("one run of a kind at a time, and only where it is switched on") {
    Runs test;
    std::string second;
    std::string other;
    bool entered = false;
    test.while_running = [&] {
        if (std::exchange(entered, true)) return;
        try {
            (void)test.runner.fix(problem_of(kWeb));
        } catch (const InFlight& error) {
            second = error.what();
        }
        other = refusal([&] { (void)test.runner.investigate(problem_of(kWeb)); });
    };
    (void)test.runner.fix(problem_of(kWeb));
    LAPILLI_CHECK_EQ(second, std::string("auto-fix already in flight"));
    LAPILLI_CHECK_EQ(other, std::string());
    LAPILLI_CHECK_EQ(refusal([&] { (void)test.runner.fix(problem_of(R"({"code":"web","cwd":"/site/web"})")); }), std::string("auto_fix not enabled for web"));
    LAPILLI_CHECK_EQ(refusal([&] { (void)test.runner.fix(problem_of(R"({"code":"web","auto_fix":{"enabled":true}})")); }), std::string("no working_dir resolvable for web"));
    // Each refusal gave its place back.
    LAPILLI_CHECK_EQ(test.runner.fix(problem_of(kWeb)).state, std::string("succeeded"));
}
