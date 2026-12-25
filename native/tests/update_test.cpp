// Domain: update
// Stage 5c-2: updates over real git repositories in a temp folder (src/update/*.test.ts), the leftover-lock
// rules (src/shared/git-lock-recovery.test.ts), and how far a deploy got (new in C++).
#include "backend/update_routes.hpp"
#include "daily/daily_store.hpp"
#include "db/excubitor_schema.hpp"
#include "process/exec_capture.hpp"
#include "process/git_lock_recovery.hpp"
#include "support/test_support.hpp"
#include "update/apply.hpp"
#include "update/checkout.hpp"
#include "update/steps.hpp"

#include <lapilli/test/check.hpp>

#include <chrono>
#include <mutex>
#include <thread>

using namespace excubitor;
using lapilli::Json;
namespace up = excubitor::update;
namespace pr = excubitor::process;
namespace lc = excubitor::local_control;

namespace {

std::string git(const std::string& cwd, std::vector<std::string> args) {
    std::vector<std::string> all{"-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "commit.gpgsign=false", "-c", "init.defaultBranch=main"};
    all.insert(all.end(), args.begin(), args.end());
    const auto result = pr::exec_capture("git", all, cwd, std::chrono::seconds(20));
    LAPILLI_CHECK(result.ok);
    return result.stdout_text;
}

/** An origin, a clone in `work`, and a second clone that commits to the origin. */
struct Repos {
    test::TempDir dir;
    std::string work = dir.file("work");
    std::string other = dir.file("other");
    Repos() {
        dir.write("other/server/a.txt", "1\n");
        git(other, {"init", "-q"});
        git(other, {"add", "-A"});
        git(other, {"commit", "-q", "-m", "first"});
        git(dir.str(), {"clone", "-q", "--bare", other, dir.file("origin.git")});
        git(other, {"remote", "add", "origin", dir.file("origin.git")});
        git(dir.str(), {"clone", "-q", dir.file("origin.git"), work});
    }
    void push(const std::string& file, const std::string& text) {
        dir.write("other/" + file, text);
        git(other, {"add", "-A"});
        git(other, {"commit", "-q", "-m", "change " + file});
        git(other, {"push", "-q", "origin", "HEAD"});
    }
};

std::string names(const std::vector<up::StepResult>& steps) {
    std::string out;
    for (const auto& step : steps) out += step.step + (step.ok ? "+ " : "- ");
    return out;
}

const pr::ExecResult kLocked{false, 128, "", "fatal: Unable to create 'C:/workspace/example/.git/index.lock': File exists."};
const pr::ExecResult kDirs{true, 0, "C:/workspace/example/.git\nC:/workspace/example/.git\n", ""};

struct LockRun {
    std::vector<pr::ExecResult> results;
    std::vector<std::string> commands;
    bool present = true;
    pr::ExecResult recover(const std::vector<std::string>& args, const pr::ExecResult& failure, std::optional<std::string> structor = "C:\\s\\structor.exe") {
        pr::GitLockDeps deps;
        deps.run = [this](const std::string& command, const std::vector<std::string>& given, const std::string&, std::chrono::milliseconds) {
            commands.push_back(command + " " + given[0]);
            const auto result = results.at(commands.size() - 1);
            return result;
        };
        deps.is_file = [this](const std::string&) { return present; };
        deps.structor = std::move(structor);
        return pr::recover_git_lock("git", args, "C:/workspace/example", failure, deps);
    }
};

} // namespace

LAPILLI_TEST("checkout root: up to two folders above, never the workspace itself") {
    test::TempDir dir;
    std::filesystem::create_directories(dir.file("Repo/.git"));
    std::filesystem::create_directories(dir.file("Repo/a/b/c"));
    std::filesystem::create_directories(dir.file("Plain/x"));
    std::filesystem::create_directories(dir.file(".git"));
    LAPILLI_CHECK(up::find_git_root(dir.file("Repo/a/b"), dir.str()).has_value());
    LAPILLI_CHECK(!up::find_git_root(dir.file("Repo/a/b/c"), dir.str()).has_value());
    LAPILLI_CHECK(!up::find_git_root(dir.file("Plain/x"), dir.str()).has_value());
    LAPILLI_CHECK(up::find_git_root(dir.file("Plain/x"), std::nullopt).has_value());
    LAPILLI_CHECK_EQ(up::resolve_checkout_root(std::nullopt, dir.str()).note.value_or(""), std::string("no_repo"));
    LAPILLI_CHECK_EQ(up::resolve_checkout_root(dir.file("none"), dir.str()).note.value_or(""), std::string("dir_missing"));
    LAPILLI_CHECK_EQ(up::resolve_checkout_root(dir.file("Plain/x"), dir.str()).note.value_or(""), std::string("not_git"));
}

LAPILLI_TEST("update state: behind, ahead and dirty; a shared folder is read once and keeps its own code") {
    Repos repos;
    repos.push("b.txt", "2\n");
    const up::Checkouts checkouts(repos.dir.str());
    const Json service{{"code", "s"}, {"cwd", repos.work + "/server"}};
    LAPILLI_CHECK_EQ(checkouts.check(service, false).behind, 0LL);
    const auto fetched = checkouts.check(service, true);
    LAPILLI_CHECK_EQ(fetched.behind, 1LL);
    LAPILLI_CHECK_EQ(fetched.branch.value_or(""), std::string("main"));
    LAPILLI_CHECK(fetched.fetched && !fetched.note);
    repos.dir.write("work/new.txt", "x");
    const auto all = checkouts.check_all(Json{{"services", Json::array({service, Json{{"code", "none"}}, Json{{"code", "t"}, {"cwd", repos.work + "/server"}}})}}, false);
    LAPILLI_CHECK_EQ(all.size(), std::size_t{3});
    LAPILLI_CHECK(all[0].dirty && all[2].dirty);
    LAPILLI_CHECK_EQ(all[1].note.value_or("") + all[2].code, std::string("no_repot"));
    LAPILLI_CHECK_EQ(checkouts.recent_commits(service, 5)["commits"][0]["subject"], Json("first"));
    const Json nowhere = checkouts.recent_commits(Json{{"code", "x"}}, 5);
    LAPILLI_CHECK(nowhere["commits"].empty() && nowhere["note"] == "no_repo");
    LAPILLI_CHECK_EQ(lapilli::json::stringify(up::parse_branch_list("* main\n  dev\n(HEAD detached at 1)\n", "origin/HEAD -> origin/main\norigin/main\n", "main")),
                     std::string(R"([{"name":"main","current":true,"remote":false},{"name":"dev","current":false,"remote":false},{"name":"origin/main","current":false,"remote":true}])"));
}

LAPILLI_TEST("update steps: main and the branch are fast-forwarded; a split branch stops there") {
    Repos repos;
    const up::Checkouts checkouts(repos.dir.str());
    const up::UpdateSteps steps(checkouts, {});
    git(repos.work, {"checkout", "-q", "-b", "side"});
    git(repos.work, {"push", "-q", "origin", "side"});
    repos.push("b.txt", "2\n");
    LAPILLI_CHECK_EQ(names(steps.fast_forward(repos.work, "side")), std::string("main+ fetch+ pull+ "));
    LAPILLI_CHECK_EQ(git(repos.work, {"rev-parse", "main"}), git(repos.other, {"rev-parse", "HEAD"}));
    git(repos.work, {"checkout", "-q", "main"});
    repos.dir.write("work/own.txt", "x");
    git(repos.work, {"add", "-A"});
    git(repos.work, {"commit", "-q", "-m", "own"});
    repos.push("c.txt", "3\n");
    LAPILLI_CHECK_EQ(names(steps.fast_forward(repos.work, "main")), std::string("main- "));
}

LAPILLI_TEST("update steps: submodules, install and build run what the catalog and package.json ask for") {
    test::TempDir dir;
    std::vector<std::string> ran;
    bool ok = true;
    const up::Checkouts checkouts(dir.str());
    const up::UpdateSteps steps(checkouts, [&](const std::string& command, const std::vector<std::string>& args, const std::string&, std::chrono::milliseconds, bool shell) {
        std::string line = command;
        for (const auto& arg : args) line += " " + arg;
        ran.push_back(line + (shell ? " [shell]" : ""));
        return pr::ExecResult{ok, ok ? 0 : 1, "", ok ? "" : "broken"};
    });
    LAPILLI_CHECK(!steps.sync_submodules(dir.str()));
    LAPILLI_CHECK(!steps.install(dir.str()));
    LAPILLI_CHECK(!steps.build(Json::object(), dir.str(), true));
    dir.write(".gitmodules", "");
    dir.write("package.json", R"({"scripts":{"build":"tsc"}})");
    LAPILLI_CHECK_EQ(steps.sync_submodules(dir.str())->detail, std::string("up to date"));
    LAPILLI_CHECK(steps.install(dir.str())->ok);
    LAPILLI_CHECK(!steps.build(Json::object(), dir.str(), false));
    LAPILLI_CHECK(steps.build(Json::object(), dir.str(), true)->ok);
    LAPILLI_CHECK(steps.build(Json{{"build_command", "make all"}}, dir.str(), false)->ok);
    LAPILLI_CHECK_EQ(ran.size(), std::size_t{5});
    LAPILLI_CHECK_EQ(ran[0] + "|" + ran[1], std::string("git submodule sync --recursive|git submodule update --init --recursive"));
    LAPILLI_CHECK_EQ(ran[2] + "|" + ran[3] + "|" + ran[4], std::string("npm install --include=dev --no-save [shell]|npm run build [shell]|make all [shell]"));
    ok = false;
    LAPILLI_CHECK_EQ(steps.sync_submodules(dir.str())->detail, std::string("broken"));
    LAPILLI_CHECK_EQ(up::output_tail(" " + std::string(801, 'x') + " "), "…" + std::string(800, 'x'));
}

LAPILLI_TEST("apply: stops at the first failure, restarts only a running service, and leaves the outcome in audit_log") {
    Repos repos;
    repos.push("b.txt", "2\n");
    const std::string path = repos.dir.file("db.sqlite");
    {
        db::Database create(path, true);
        db::ensure_excubitor_schema(create);
        create.exec("INSERT INTO hosts (id, hostname, name) VALUES ('h', 'pc', 'pc')");
        create.exec("INSERT INTO services (id, code, name, catalog_snapshot) VALUES ('s', 's', 's', '{}')");
        create.exec("INSERT INTO service_instances (id, service_id, host_id, state) VALUES ('i', 's', 'h', 'running')");
    }
    db::SharedDatabase database(path);
    const up::Checkouts checkouts(repos.dir.str());
    const up::UpdateSteps steps(checkouts, {});
    std::vector<std::string> asked;
    const lc::ServiceAdapter control([&asked](const lc::RequestInput& input, const lc::ClientOptions&) {
        asked.push_back(input.action + " " + input.target.code + " by " + input.actor + (input.built ? " built" : ""));
        return lapilli::json::parse(R"({"payload":{"kind":"control-result","value":{"ok":true,"stdout":"back","stderr":"","exit_code":0,"command":"c"}}})");
    });
    const up::ApplyDeps deps{&database, &steps, &control, [] { return std::string("u1"); }};
    const Json service{{"code", "s"}, {"cwd", repos.work}, {"build_command", "echo built"}};
    repos.dir.write("work/dirty.txt", "x");
    LAPILLI_CHECK_EQ(up::apply_update(service, "me", {}, deps)["steps"][0]["step"], Json("dirty_check"));
    std::filesystem::remove(repos.dir.file("work/dirty.txt"));
    const Json applied = up::apply_update(service, "me", {}, deps);
    std::string order;
    for (const Json& step : applied["steps"]) order += step["step"].get<std::string>() + " ";
    LAPILLI_CHECK_EQ(order, std::string("main fetch pull build restart "));
    LAPILLI_CHECK_EQ(applied["ok"], Json(true));
    LAPILLI_CHECK_EQ(asked.size() == 1 ? asked[0] : "", std::string("restart s by me built"));
    // Nothing was built here: the restart does it.
    asked.clear();
    LAPILLI_CHECK_EQ(up::apply_update(Json{{"code", "s"}, {"cwd", repos.work}}, "me", {}, deps)["ok"], Json(true));
    LAPILLI_CHECK_EQ(asked.size() == 1 ? asked[0] : "", std::string("restart s by me"));
    LAPILLI_CHECK_EQ(up::apply_update(service, "me", {true, false}, deps)["steps"].back()["detail"], Json("skipped (restart=false)"));
    const auto audits = database.with([](db::Database& db) { return db.all("SELECT payload FROM audit_log WHERE action = 'service.update' ORDER BY id"); });
    LAPILLI_CHECK_EQ(audits.size(), std::size_t{4});
    // Never beside the daily update, and the slot is given back each time.
    LAPILLI_CHECK(database.with([](db::Database& db) { return db.all("SELECT 1 FROM daily_manual_updates"); }).empty());
    database.with([](db::Database& db) { return daily::DailyStore(db).begin_run("2026-12-24", "r", "t").has_value(); });
    LAPILLI_CHECK_EQ(up::apply_update(service, "me", {}, deps)["steps"][0]["step"], Json("busy"));
}

LAPILLI_TEST("daily store: a failed run with a checkpoint can be taken up again, once") {
    db::Database database(":memory:", true);
    db::ensure_excubitor_schema(database);
    daily::DailyStore store(database);
    Json run = *store.begin_run("2026-12-24", "r1", "2026-12-24T00:00:00.000Z");
    LAPILLI_CHECK(!store.begin_manual_update("m"));
    run["status"] = "failed";
    store.save_run(run);
    LAPILLI_CHECK(!store.retry_recovery("r1"));
    run["checkpoint"] = Json{{"path", "x"}};
    store.save_run(run);
    LAPILLI_CHECK(store.begin_manual_update("m"));
    LAPILLI_CHECK(!store.retry_recovery("r1"));
    store.end_manual_update("m");
    LAPILLI_CHECK(store.retry_recovery("r1"));
    LAPILLI_CHECK_EQ(store.runs()[0]["status"], Json("running"));
    LAPILLI_CHECK(!store.retry_recovery("r1"));
}

LAPILLI_TEST("leftover lock: Structor is asked once and git is not run again") {
    LockRun cleared;
    cleared.results = {kDirs, {true, 0, "{}", ""}};
    const auto after = cleared.recover({"merge", "--ff-only", "origin/main"}, kLocked);
    LAPILLI_CHECK_EQ(cleared.commands.size() == 2 ? cleared.commands[1] : "", std::string("C:\\s\\structor.exe lock"));
    LAPILLI_CHECK(!after.ok && after.code == 128);
    LAPILLI_CHECK(after.stderr_text.find("Git command was not retried") != std::string::npos);

    LockRun held;
    held.results = {kDirs, {false, 3, R"({"error":{"code":"lock_held","message":"another process holds the lock"}})", ""}};
    const auto refused = held.recover({"fetch", "origin"}, {false, 1, "", "error: cannot lock ref 'refs/remotes/origin/main': Unable to create 'C:/workspace/example/.git/refs/remotes/origin/main.lock': File exists.\r\n"});
    LAPILLI_CHECK(refused.code == 3 && refused.stderr_text.find("[lock_held] another process holds the lock") != std::string::npos);

    LockRun hidden;
    hidden.results = {kDirs, {false, 3, R"({"error":{"code":"git_failed","message":"raw child output"}})", ""}};
    const auto wrapped = hidden.recover({"fetch"}, kLocked);
    LAPILLI_CHECK(wrapped.stderr_text.find("could not inspect the checkout") != std::string::npos);
    LAPILLI_CHECK(wrapped.stderr_text.find("raw child output") == std::string::npos);

    LockRun linked;
    linked.results = {{true, 0, "C:/workspace/primary/.git/worktrees/example\nC:/workspace/primary/.git\n", ""}, {true, 0, "{}", ""}};
    (void)linked.recover({"update-ref"}, {false, 128, "", "fatal: update_ref failed for ref 'refs/heads/main': cannot lock ref 'refs/heads/main': unable to create 'C:/workspace/primary/.git/refs/heads/main.lock': File exists."});
    LAPILLI_CHECK_EQ(linked.commands.size(), std::size_t{2});

    LockRun unset;
    unset.results = {kDirs};
    const auto unavailable = unset.recover({"add", "."}, kLocked, std::nullopt);
    LAPILLI_CHECK(!unavailable.code && unavailable.stderr_text.find("Structor unavailable") != std::string::npos);
    LAPILLI_CHECK_EQ(pr::structor_executable("C:/profile").value_or(""), std::string("C:\\profile\\Structor\\bin\\structor.exe"));
    LAPILLI_CHECK(!pr::structor_executable("C:profile") && !pr::structor_executable("/profile"));
}

LAPILLI_TEST("leftover lock: anything else is left alone") {
    for (const char* path : {".git/modules/child/index.lock", ".git/refs/../../outside.lock"}) {
        LockRun run;
        run.results = {kDirs};
        LAPILLI_CHECK_EQ(run.recover({"fetch"}, {false, 128, "", "fatal: Unable to create 'C:/workspace/example/" + std::string(path) + "': File exists."}).code.value_or(0), 128LL);
        LAPILLI_CHECK_EQ(run.commands.size(), std::size_t{1});
    }
    LockRun gone;
    gone.results = {kDirs};
    gone.present = false;
    (void)gone.recover({"fetch"}, kLocked);
    LAPILLI_CHECK_EQ(gone.commands.size(), std::size_t{1});
    LockRun none;
    (void)none.recover({"status"}, kLocked);
    (void)none.recover({"fetch"}, {false, 128, "", "remote: " + kLocked.stderr_text});
    (void)none.recover({"fetch"}, {false, 128, "", "remote: progress\r" + kLocked.stderr_text});
    (void)none.recover({"merge"}, {false, std::nullopt, "", kLocked.stderr_text + "\n[timeout]"});
    LAPILLI_CHECK(none.commands.empty());
}

LAPILLI_TEST("exec capture: no shell, no exit code for a command that did not start or ran out of time") {
    test::TempDir dir;
    const auto missing = pr::exec_capture("no-such-program-here", {}, dir.str());
    LAPILLI_CHECK(!missing.ok && !missing.code && missing.stderr_text.find("ENOENT") != std::string::npos);
    LAPILLI_CHECK(!pr::safe_exec("git", {"rev-parse", "HEAD"}, dir.str()).has_value());
#ifndef _WIN32
    const auto late = pr::exec_capture("sleep", {"5"}, dir.str(), std::chrono::milliseconds(50));
    LAPILLI_CHECK(!late.code && late.stderr_text == "\n[timeout]");
#endif
    LAPILLI_CHECK(pr::is_git_command("C:\\Git\\cmd\\GIT.exe") && !pr::is_git_command("github"));
}

LAPILLI_TEST("deploy stage: the first thing still missing between origin and a healthy service") {
    using backend::deploy_stage;
    backend::DeployFacts facts;
    LAPILLI_CHECK_EQ(deploy_stage(facts).stage, std::string("unknown"));
    facts.behind = 3;
    LAPILLI_CHECK_EQ(deploy_stage(facts).stage, std::string("behind"));
    facts.last_update_ok = false;
    LAPILLI_CHECK_EQ(deploy_stage(facts).stage, std::string("update_failed"));
    facts = {0, true, "mismatch", "running", true};
    LAPILLI_CHECK_EQ(deploy_stage(facts).stage, std::string("restart_pending"));
    facts.versions = "match";
    LAPILLI_CHECK_EQ(deploy_stage(facts).stage, std::string("done"));
    facts.health_ok = false;
    LAPILLI_CHECK_EQ(deploy_stage(facts).stage, std::string("unhealthy"));
    facts.state = "crashed";
    LAPILLI_CHECK_EQ(deploy_stage(facts).stage, std::string("stopped"));
}

LAPILLI_TEST("updates: a fetch asked for while a check without one is under way is done after it, once") {
    backend::CatalogState catalog;
    const update::Checkouts checkouts(std::nullopt);
    std::vector<bool> checked;
    std::mutex mutex;
    backend::Updates* asked = nullptr;
    backend::UpdatesDeps deps;
    deps.catalog = &catalog;
    deps.checkouts = &checkouts;
    deps.now_ms = [] { return 1000LL; };
    deps.log = [&](int, const std::string&, const Json& fields) {
        std::unique_lock lock(mutex);
        checked.push_back(fields.at("fetch").get<bool>());
        lock.unlock();
        // Within the check, as a request that comes in just then; a second one while it fetches adds nothing.
        (void)asked->snapshot(true);
    };
    backend::Updates updates(deps);
    asked = &updates;
    updates.start();
    for (int i = 0; i < 500 && (updates.last().refreshing || !updates.last().fetched); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    updates.stop();
    LAPILLI_CHECK(updates.last().fetched);
    LAPILLI_CHECK_EQ(checked.size(), std::size_t{2});
    LAPILLI_CHECK(!checked[0] && checked[1]);
}
