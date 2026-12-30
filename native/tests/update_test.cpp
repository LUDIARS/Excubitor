// Domain: update
// The wire-v4 checkout and apply cases, on real disposable local git repositories.

#include "daily/daily_store.hpp"
#include "db/excubitor_schema.hpp"
#include "process/exec_capture.hpp"
#include "support/git_repos.hpp"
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

using test::git;
using test::Repos;

std::string names(const std::vector<up::StepResult>& steps) {
    std::string out;
    for (const auto& step : steps) out += step.step + (step.ok ? "+ " : "- ");
    return out;
}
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
    LAPILLI_CHECK_EQ(names(steps.fast_forward(repos.work, "side", up::Progress::none())), std::string("main+ fetch+ pull+ "));
    LAPILLI_CHECK_EQ(git(repos.work, {"rev-parse", "main"}), git(repos.other, {"rev-parse", "HEAD"}));
    git(repos.work, {"checkout", "-q", "main"});
    repos.dir.write("work/own.txt", "x");
    git(repos.work, {"add", "-A"});
    git(repos.work, {"commit", "-q", "-m", "own"});
    repos.push("c.txt", "3\n");
    LAPILLI_CHECK_EQ(names(steps.fast_forward(repos.work, "main", up::Progress::none())), std::string("main- "));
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
    const lc::ServiceAdapter control([&asked](const lc::RequestInput& input, const lc::ClientOptions&, bool built) {
        asked.push_back(input.action + " " + input.target.code + " by " + input.actor + (built ? " built" : ""));
        return lapilli::json::parse(R"({"payload":{"kind":"control-result","value":{"ok":true,"stdout":"back","stderr":"","exit_code":0,"command":"c"}}})");
    });
    up::WorkSlots slots;
    const up::ApplyDeps deps{&database, &steps, &control, [] { return std::string("u1"); }, &slots};
    const Json service{{"code", "s"}, {"cwd", repos.work}, {"build_command", "echo built"}};
    for (const char* reserved : {"concordia","excubitor","redis-local"}) {
        LAPILLI_CHECK_EQ(up::apply_update(Json{{"code",reserved},{"cwd",repos.work}}, "me", {}, deps)["ok"], Json(false));
    }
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
    // Nor beside another operation in the same checkout.
    auto place = slots.take({up::occupancy_of(service).keys, false});
    LAPILLI_CHECK_EQ(up::apply_update(Json{{"code", "other"}, {"cwd", repos.work + "/server"}}, "me", {}, deps)["steps"][0]["step"], Json("busy"));
    place.reset();
    // Never beside the daily update, and the slot is given back each time.
    LAPILLI_CHECK(database.with([](db::Database& db) { return db.all("SELECT 1 FROM daily_manual_updates"); }).empty());
    database.with([](db::Database& db) { return daily::DailyStore(db).begin_run("2026-12-24", "r", "t").has_value(); });
    LAPILLI_CHECK_EQ(up::apply_update(service, "me", {}, deps)["steps"][0]["step"], Json("busy"));
}
