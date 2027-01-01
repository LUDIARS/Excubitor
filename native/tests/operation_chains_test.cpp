// Domain: service-chain
// operation.request and service.update as chains (spec/interface/operations.md), over real git repositories and the real
// queue: which units there are and how each ends, what is refused, and that one request is done once.
#include "support/operation_site.hpp"

using namespace excubitor;
using lapilli::Json;
using test::parse;
using test::result_of;
using test::units;
namespace lc = excubitor::local_control;
namespace ops = excubitor::operations;
using Site = test::OperationSite;

LAPILLI_TEST("a deployment: each unit in turn, the supervisor's below the restart, and the row of the queue beside it") {
    Site site;
    site.repos.push("b.txt", "2\n");
    site.may_build(false);
    const char* deploy = R"("target":{"kind":"service","code":"alpha"},"action":"deploy")";
    LAPILLI_CHECK_EQ(site.ask("c-1", deploy), std::string("200 pending"));
    site.until_building(1);
    // The same request again is the same work.
    LAPILLI_CHECK_EQ(site.ask("c-1", deploy), std::string("200 pending"));
    LAPILLI_CHECK_EQ(site.ask("c-1", R"("target":{"kind":"service","code":"beta"},"action":"deploy")"), std::string("409 CHAIN_CONFLICT"));
    site.may_build(true);
    const Json done = site.ended("c-1");
    LAPILLI_CHECK_EQ(units(done), std::string("operation-deploy check fetch merge submodules install build restart check spawn "));
    const std::string head = test::git(site.repos.other, {"rev-parse", "--short=12", "HEAD"}).substr(0, 12);
    LAPILLI_CHECK_EQ(done["data"]["gitHash"], Json(head));
    LAPILLI_CHECK_EQ(result_of(done, "merge")["gitHash"], Json(head));
    LAPILLI_CHECK_EQ(result_of(done, "build")["outputTail"], Json("built"));
    const auto rows = site.store->recent(5);
    LAPILLI_CHECK_EQ(rows.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(done["data"]["id"], Json(rows[0].id));
    LAPILLI_CHECK_EQ(rows[0].status, std::string("succeeded"));
    const auto asked = site.supervisor.requests(1);
    LAPILLI_CHECK(asked.size() == 1 && asked[0].action == "restart" && asked[0].built);
}

LAPILLI_TEST("what fails says so in its unit, and the later ones are skipped") {
    Site site;
    site.build_ok = false;
    LAPILLI_CHECK_EQ(site.ask("c-1", R"("target":{"kind":"service","code":"alpha"},"action":"reflect")"), site.ask("c-1", R"("target":{"kind":"service","code":"alpha"},"action":"reflect")"));
    const Json broken = site.ended("c-1");
    LAPILLI_CHECK_EQ(units(broken), std::string("operation-reflect:failed:child-failed check build:failed:build-failed restart:skipped "));
    LAPILLI_CHECK_EQ(result_of(broken, "build")["outputTail"], Json("broken"));
    LAPILLI_CHECK(site.supervisor.requests(0).empty());

    // The supervisor refuses: its reason is the restart's.
    site.build_ok = true;
    site.supervisor.answer = [](const lc::UnitRequest&) { return parse(R"({"state":"rejected","error":{"code":"SERVICE_BUSY","message":"busy"}})"); };
    (void)site.ask("c-2", R"("target":{"kind":"service","code":"alpha"},"action":"restart")");
    LAPILLI_CHECK_EQ(units(site.ended("c-2")), std::string("operation-control:failed:child-failed control:failed:service-busy "));

    site.repos.dir.write("work/dirty.txt", "x");
    LAPILLI_CHECK_EQ(site.ask("c-3", R"("target":{"kind":"service","code":"alpha"},"action":"update")"), std::string("409 dirty_worktree"));
    (void)site.ask("c-4", R"("restart":false)", "/api/v1/services/alpha/update");
    LAPILLI_CHECK_EQ(units(site.ended("c-4")),
                     std::string("service-update:failed:child-failed check:failed:dirty-worktree fetch:skipped merge:skipped submodules:skipped install:skipped build:skipped "));
    // The changes put aside, the same is possible.
    (void)site.ask("c-5", R"("target":{"kind":"service","code":"alpha"},"action":"stash")");
    const Json stashed = site.ended("c-5");
    LAPILLI_CHECK_EQ(units(stashed), std::string("operation-stash stash "));
    LAPILLI_CHECK(result_of(stashed, "stash")["commit"].get<std::string>().size() >= 40);
}

LAPILLI_TEST("service.update: a stopped service is left stopped") {
    Site site;
    (void)site.ask("c-1", R"("install":false)", "/api/v1/services/beta/update");
    LAPILLI_CHECK_EQ(units(site.ended("c-1")), std::string("service-update check fetch merge submodules build restart "));
    LAPILLI_CHECK(site.supervisor.requests(0).empty());
    LAPILLI_CHECK_EQ(site.database->with([](db::Database& db) { return db.all("SELECT 1 FROM audit_log WHERE action = 'service.update' AND target_id = 'beta'"); }).size(), std::size_t{1});
}

LAPILLI_TEST("two services at once; what would have to wait is refused, and nothing beside the daily update") {
    Site site;
    site.may_build(false);
    LAPILLI_CHECK_EQ(site.ask("c-1", R"("target":{"kind":"service","code":"alpha"},"action":"deploy")"), std::string("200 pending"));
    LAPILLI_CHECK_EQ(site.ask("c-2", R"("target":{"kind":"service","code":"beta"},"action":"deploy")"), std::string("200 pending"));
    site.until_building(2);
    LAPILLI_CHECK_EQ(site.ask("c-3", R"("target":{"kind":"service","code":"alpha"},"action":"restart")"), std::string("409 operation_busy later"));
    // Another service in the same checkout.
    LAPILLI_CHECK_EQ(site.ask("c-3", R"("target":{"kind":"service","code":"twin"},"action":"reflect")"), std::string("409 operation_busy later"));
    LAPILLI_CHECK_EQ(site.ask("c-3", R"("target":{"kind":"excubitor"},"action":"stash")"), std::string("409 operation_busy later"));
    site.may_build(true);
    LAPILLI_CHECK_EQ(site.ended("c-1")["chainState"], Json("succeeded"));
    LAPILLI_CHECK_EQ(site.ended("c-2")["chainState"], Json("succeeded"));
    site.runner->idle();
    site.database->with([](db::Database& db) { return daily::DailyStore(db).begin_run("2026-12-24", "r", "t").has_value(); });
    LAPILLI_CHECK_EQ(site.ask("c-3", R"("target":{"kind":"service","code":"alpha"},"action":"restart")"), std::string("409 daily_update_active later"));
}

LAPILLI_TEST("what no chain is made of, and a token that is kept nowhere") {
    Site site;
    LAPILLI_CHECK_EQ(site.ask("c-1", R"("target":{"kind":"service","code":"alpha"},"action":"service-update")"), std::string("400 invalid_body"));
    LAPILLI_CHECK_EQ(site.ask("c-1", R"("target":{"kind":"service","code":"alpha"},"action":"dance")"), std::string("400 invalid_body"));
    LAPILLI_CHECK_EQ(site.ask("c-1", R"("target":{"kind":"service","code":"none"},"action":"restart")"), std::string("404 service_not_found"));
    LAPILLI_CHECK_EQ(site.ask("c-1", R"("force":true)", "/api/v1/services/alpha/update"), std::string("400 invalid_body"));
    LAPILLI_CHECK_EQ(site.ask("c-1", R"("install":true)", "/api/v1/services/none/update"), std::string("404 not_found"));
    LAPILLI_CHECK_EQ(site.ask("c-1", R"("install":true)", "/api/v1/services/excubitor/update"), std::string("409 use_excubitor_service_target"));
    LAPILLI_CHECK_EQ(site.store->recent(5).size(), std::size_t{0});

    (void)site.ask("c-1", R"("target":{"kind":"service","code":"concordia"},"action":"concordia-federation-site","federation_site":{"hq_url":"wss://hq.example/ws","site_id":"s1","token":"secret-token"})");
    LAPILLI_CHECK_EQ(units(site.ended("c-1")), std::string("operation-concordia-site apply "));
    const auto kept = site.database->with([](db::Database& db) {
        std::string all;
        for (const char* table : {"federation_operations", "process_chains"}) {
            for (const auto& row : db.all(std::string("SELECT * FROM ") + table)) {
                for (const auto& cell : row) all += db::as_text(cell).value_or("") + "\n";
            }
        }
        return all;
    });
    LAPILLI_CHECK(kept.find("hq.example") != std::string::npos && kept.find("secret-token") == std::string::npos);
}

LAPILLI_TEST("a restart of Excubitor itself: the next process goes on in the same chain, as often as it takes") {
    Site site;
    const char* restart = R"("target":{"kind":"excubitor"},"action":"restart")";
    const Json taken = parse(R"({"ok":true,"payload":{"kind":"control-result","value":{"ok":true,"stdout":"","stderr":"","exit_code":0,"command":""}}})");
    site.plain = [&](const lc::RequestInput&) { return taken; };
    const auto until = [&site](const std::string& chain, const std::string& wanted) {
        std::string seen;
        for (int i = 0; i < 1000 && seen != wanted; ++i) {
            seen = units(parse(site.call("GET", "/api/chains/" + chain + "/1", "", "afterSeq=0").body));
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return seen;
    };
    const auto status = [&site](const std::string& id) { return site.store->get(id)->status; };
    const std::string head = test::git(site.repos.other, {"rev-parse", "HEAD"}).substr(0, 12);
    (void)site.ask("c-1", restart);
    LAPILLI_CHECK_EQ(until("c-1", "operation-control:running restart-backend:running restart-supervisor:accepted refresh-viewer:accepted "),
                     std::string("operation-control:running restart-backend:running restart-supervisor:accepted refresh-viewer:accepted "));
    const std::string id = parse(site.call("GET", "/api/chains/c-1/1", "", "afterSeq=0").body)["data"]["id"];
    for (int i = 0; i < 1000 && status(id) != "restarting"; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const std::string expected = site.store->get(id)->meta["expected_hash"];
    LAPILLI_CHECK(head.starts_with(expected) || expected.starts_with(head));

    // The first process after it ends too, in the middle of the supervisor's part.
    std::atomic<bool> reached = false;
    site.recover_self = [&](ops::Record&, const std::string&, const std::atomic<bool>& stopping, update::Progress& progress) {
        progress.enter("restart-supervisor");
        reached = true;
        while (!stopping) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        throw std::runtime_error("interrupted");
    };
    site.halt();
    site.boot(expected);
    for (int i = 0; i < 1000 && !reached; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    // The same request again only reads how far it is.
    LAPILLI_CHECK_EQ(site.ask("c-1", restart), std::string("200 pending"));
    LAPILLI_CHECK_EQ(units(parse(site.call("GET", "/api/chains/c-1/1", "", "afterSeq=0").body)), std::string("operation-control:running restart-backend restart-supervisor:running refresh-viewer:accepted "));
    site.recover_self = [](ops::Record&, const std::string&, const std::atomic<bool>&, update::Progress& progress) {
        progress.enter("restart-supervisor");
        progress.enter("refresh-viewer");
    };
    site.halt();
    LAPILLI_CHECK_EQ(status(id), std::string("restarting"));
    site.boot(expected);
    const Json done = site.ended("c-1");
    LAPILLI_CHECK_EQ(units(done), std::string("operation-control restart-backend restart-supervisor refresh-viewer "));
    LAPILLI_CHECK_EQ(done["data"]["id"], Json(id));
    for (int i = 0; i < 1000 && status(id) != "succeeded"; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    LAPILLI_CHECK_EQ(status(id), std::string("succeeded"));

    // Another version than the one that was expected.
    (void)site.ask("c-2", restart);
    (void)until("c-2", "operation-control:running restart-backend:running restart-supervisor:accepted refresh-viewer:accepted ");
    const std::string second = parse(site.call("GET", "/api/chains/c-2/1", "", "afterSeq=0").body)["data"]["id"];
    for (int i = 0; i < 1000 && status(second) != "restarting"; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(5));
    site.halt();
    site.boot("another");
    LAPILLI_CHECK_EQ(units(site.ended("c-2")), std::string("operation-control:failed:child-failed restart-backend:failed:version-mismatch restart-supervisor:skipped refresh-viewer:skipped "));
}

LAPILLI_TEST("what cannot be made here is refused before the checkout changes: Node.js packages, Excubitor's own programs, signed artifacts") {
    Site site;
    // Excubitor without a build command: a restart would show the new checkout's version over the old programs.
    (void)site.ask("c-1", R"("target":{"kind":"excubitor"},"action":"deploy")");
    LAPILLI_CHECK(units(site.ended("c-1")).find("fetch:skipped") != std::string::npos);
    LAPILLI_CHECK(site.supervisor.requests(0).empty());
    // Concordia comes as a signed artifact.
    LAPILLI_CHECK_EQ(site.ask("c-2", R"("restart":false)", "/api/v1/services/concordia/update"), std::string("409 not_a_checkout_target"));

    Json known = *site.catalog.get();
    known["services"][0]["runtime"] = "node";
    site.catalog.set(known);
    site.repos.dir.write("work/package.json", "{}");
    excubitor::test::git(site.repos.work, {"add", "."});
    excubitor::test::git(site.repos.work, {"commit", "-q", "-m", "package"});
    excubitor::test::git(site.repos.work, {"push", "-q", "origin", "HEAD:main"});
    (void)site.ask("c-3", R"("restart":false)", "/api/v1/services/alpha/update");
    LAPILLI_CHECK(units(site.ended("c-3")).find("fetch:skipped") != std::string::npos);
    (void)site.ask("c-4", R"("target":{"kind":"service","code":"alpha"},"action":"deploy")");
    LAPILLI_CHECK(units(site.ended("c-4")).find("fetch:skipped") != std::string::npos);
}
