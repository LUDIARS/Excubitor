// Domain: service-chain
// operation.request and service.update as chains (spec/interface/operations.md), over real git repositories and the real
// queue: which units there are and how each ends, what is refused, and that one request is done once.
#include "backend/chain_routes.hpp"
#include "backend/operation_routes.hpp"
#include "backend/update_routes.hpp"
#include "chain/service_lifecycle.hpp"
#include "daily/daily_store.hpp"
#include "db/excubitor_schema.hpp"
#include "operations/execute.hpp"
#include "operations/operation_chains.hpp"
#include "support/fake_supervisor.hpp"
#include "support/git_repos.hpp"

#include <lapilli/test/check.hpp>

#include <condition_variable>
#include <mutex>
#include <thread>

using namespace excubitor;
using lapilli::Json;
namespace be = excubitor::backend;
namespace lc = excubitor::local_control;
namespace ops = excubitor::operations;

namespace {

Json parse(const std::string& text) { return lapilli::json::parse(text); }

/** What the supervisor says of a restart that went well. */
constexpr const char* kRestarted = R"({"state":"completed","payload":{"kind":"service-operation","value":{"code":"alpha","changed":true,"units":[
    {"name":"check","status":"succeeded","effect":"none"},{"name":"spawn","status":"succeeded","effect":"committed"}]}}})";

/** The backend's part that does operations, on two services with a checkout each. */
struct Site {
    test::Repos repos;
    test::FakeEnv env;
    std::unique_ptr<db::SharedDatabase> database;
    be::CatalogState catalog;
    test::Supervisor supervisor;
    chain::HttpChains http;
    chain::LedgerLock lock{":memory:"};
    std::unique_ptr<chain::ChainLedger> ledger;
    std::unique_ptr<chain::ServiceChains> chains;
    std::unique_ptr<chain::ServiceLifecycle> lifecycle;
    lc::ServiceAdapter control{[](const lc::RequestInput&, const lc::ClientOptions&) -> Json { throw std::runtime_error("the chain asks for units instead"); }};
    std::unique_ptr<update::Checkouts> checkouts;
    std::unique_ptr<update::UpdateSteps> steps;
    update::WorkSlots slots;
    ops::Permits permits;
    ops::SiteTokens tokens;
    std::unique_ptr<ops::OperationStore> store;
    ops::ExecuteDeps execute;
    std::unique_ptr<ops::OperationChains> operations;
    std::unique_ptr<ops::OperationRunner> runner;
    std::unique_ptr<be::Updates> updates;
    std::unique_ptr<be::ApiRouter> router;
    std::mutex mutex;
    std::condition_variable changed;
    /** The build waits until this is set. */
    bool build_may_end = true;
    bool build_ok = true;
    int building = 0;

    Site() {
        const std::string path = repos.dir.file("excubitor.sqlite");
        {
            db::Database created(path, true);
            db::ensure_excubitor_schema(created);
            created.exec("INSERT INTO hosts (id, hostname, name) VALUES ('h', 'pc', 'pc')");
            created.exec("INSERT INTO services (id, code, name, catalog_snapshot) VALUES ('a', 'alpha', 'A', '{}'), ('b', 'beta', 'B', '{}')");
            created.exec("INSERT INTO service_instances (id, service_id, host_id, state) VALUES ('i', 'a', 'h', 'running'), ('j', 'b', 'h', 'stopped')");
        }
        database = std::make_unique<db::SharedDatabase>(path);
        test::git(repos.dir.str(), {"clone", "-q", repos.dir.file("origin.git"), repos.dir.file("beta")});
        catalog.set(Json{{"services", Json::array({Json{{"code", "alpha"}, {"name", "A"}, {"cwd", repos.work}, {"build_command", "make alpha"}},
                                                   Json{{"code", "beta"}, {"name", "B"}, {"cwd", repos.dir.file("beta")}, {"build_command", "make beta"}},
                                                   Json{{"code", "twin"}, {"name", "T"}, {"cwd", repos.work + "/server"}},
                                                   Json{{"code", "concordia"}, {"name", "C"}},
                                                   Json{{"code", "excubitor"}, {"name", "E"}, {"cwd", repos.dir.file("other")}}})}});
        const auto log = [](int, const std::string&, const Json&) {};
        const auto now = [] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); };
        const auto new_id = [] { return lc::random_uuid(); };
        ledger = std::make_unique<chain::ChainLedger>(*database);
        chain::ServiceChainsDeps chain_deps;
        chain_deps.ledger = ledger.get();
        chain_deps.lock = &lock;
        chain_deps.send = [this](const portus::ChainOutgoing& frame) { http.send(frame); };
        chain_deps.release = [](const portus::ChainDestination&) {};
        chain_deps.stop_units = [](const portus::ChainKey&, const std::vector<std::string>&) {};
        chain_deps.now_ms = now;
        chain_deps.log = log;
        chains = std::make_unique<chain::ServiceChains>(std::move(chain_deps), ops::operation_chain_declarations());
        chains->start();
        http.use(*chains);
        chain::ServiceLifecycleDeps lifecycle_deps;
        lifecycle_deps.request = [this](const lc::UnitRequest& request, const std::function<void(const Json&)>& units, const lc::ClientOptions& options) { return supervisor(request, units, options); };
        lifecycle_deps.log = log;
        lifecycle = std::make_unique<chain::ServiceLifecycle>(*chains, std::move(lifecycle_deps));
        supervisor.answer = [](const lc::UnitRequest&) { return parse(kRestarted); };

        checkouts = std::make_unique<update::Checkouts>(repos.dir.str());
        const process::ExecCapture exec = [this](const std::string& command, const std::vector<std::string>& args, const std::string& cwd, std::chrono::milliseconds timeout, bool shell) {
            if (!command.starts_with("make")) return process::exec_capture(command, args, cwd, timeout, shell);
            std::unique_lock lock(mutex);
            ++building;
            changed.notify_all();
            changed.wait_for(lock, std::chrono::seconds(20), [&] { return build_may_end; });
            --building;
            return process::ExecResult{build_ok, build_ok ? 0 : 1, "built", "broken"};
        };
        steps = std::make_unique<update::UpdateSteps>(*checkouts, exec);
        store = std::make_unique<ops::OperationStore>(*database);
        execute.catalog = [this] { return catalog.get(); };
        execute.database = database.get();
        execute.store = store.get();
        execute.steps = steps.get();
        execute.control = &control;
        execute.exec = exec;
        execute.workspace_root = checkouts->workspace_root();
        execute.slots = &slots;
        execute.apply = {database.get(), steps.get(), &control, new_id, &slots};
        const auto occupies = [this](const ops::Record& operation) { return ops::occupancy_of(operation, *catalog.get(), repos.dir.str()); };
        ops::RunnerDeps runner_deps;
        runner_deps.database = database.get();
        runner_deps.store = store.get();
        runner_deps.permits = &permits;
        runner_deps.site_tokens = &tokens;
        runner_deps.execute = [this](const ops::Job& job) {
            // Concordia is not there: its site is only seen to have the token.
            if (job.operation.action == ops::kConcordiaSiteAction) {
                job.progress->enter("apply");
                const bool there = tokens.take(job.operation.id) == "secret-token";
                job.record({"apply", there, ""});
                return there ? ops::Outcome{} : ops::Outcome::failed("no token");
            }
            return ops::execute(job, execute);
        };
        runner_deps.slots = &slots;
        runner_deps.occupies = occupies;
        runner_deps.follower = [this](const std::string& id) { return operations->follower(id); };
        runner_deps.now_ms = now;
        runner_deps.log = log;
        runner = std::make_unique<ops::OperationRunner>(std::move(runner_deps));
        const ops::AcceptDeps accept{&env, database.get(), store.get(), runner.get(), &permits, &tokens, {steps.get(), exec, repos.dir.file("other")}, new_id, now};
        ops::OperationChainsDeps deps;
        deps.chains = chains.get();
        deps.lifecycle = lifecycle.get();
        deps.accept = accept;
        deps.slots = &slots;
        deps.occupies = occupies;
        deps.log = log;
        operations = std::make_unique<ops::OperationChains>(std::move(deps));
        runner->start(std::nullopt);

        be::ApiRouterOptions options;
        options.log = log;
        options.new_id = [] { return std::string("id"); };
        options.now_ms = [] { return 0LL; };
        router = std::make_unique<be::ApiRouter>(options);
        be::add_chain_routes(*router, http);
        be::OperationRoutesDeps route_deps;
        route_deps.env = &env;
        route_deps.catalog = &catalog;
        route_deps.store = store.get();
        route_deps.accept = accept;
        route_deps.now_ms = now;
        route_deps.chains = &http;
        route_deps.operation_chains = operations.get();
        be::add_operation_routes(*router, route_deps);
        updates = std::make_unique<be::Updates>(be::UpdatesDeps{&catalog, checkouts.get(), now, 300000, log});
        be::add_update_routes(*router, *updates, {&catalog, checkouts.get(), database.get(), execute.apply, &http, operations.get(), accept});
    }
    ~Site() {
        may_build(true);
        lifecycle->stop();
        runner.reset();
        chains->stop();
    }
    Site(const Site&) = delete;
    Site& operator=(const Site&) = delete;

    void may_build(bool may) {
        std::lock_guard lock(mutex);
        build_may_end = may;
        changed.notify_all();
    }
    void until_building(int count) {
        std::unique_lock lock(mutex);
        LAPILLI_CHECK(changed.wait_for(lock, std::chrono::seconds(20), [&] { return building == count; }));
    }

    be::LocalResponse call(const std::string& method, const std::string& path, const std::string& body = "", const std::string& query = "") {
        be::LocalRequest request;
        request.method = method;
        request.path = path;
        request.query = query;
        request.headers = {{"host", "127.0.0.1:17332"}, {"content-type", "application/json"}, {"x-excubitor-actor", "tester"}};
        request.body = body;
        auto response = router->handle(request);
        LAPILLI_CHECK(response.has_value());
        return response ? std::move(*response) : be::LocalResponse{};
    }
    /** The status and either the chain's state or the error's code. */
    std::string ask(const std::string& chain, const std::string& body, const std::string& path = "/api/v1/operations") {
        const auto answer = call("POST", path, R"({"ctx":{"chain":")" + chain + R"(","call":"1","unitLimit":64,"waitMs":50},)" + body + "}");
        const Json said = parse(answer.body);
        std::string out = std::to_string(answer.status) + " ";
        if (said.contains("chainState")) return out + said["chainState"].get<std::string>();
        return out + said["error"]["code"].get<std::string>() + (said["error"]["retryable"] == true ? " later" : "");
    }
    Json ended(const std::string& chain) {
        for (int i = 0; i < 2000; ++i) {
            Json last = parse(call("GET", "/api/chains/" + chain + "/1", "", "afterSeq=0").body);
            if (last.value("chainState", "") != "pending") return last;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        LAPILLI_CHECK(false);
        return Json::object();
    }
};

/** "check fetch … " in the order they come after one another, with what is not `succeeded` said. */
std::string units(const Json& envelope) {
    std::string out;
    std::vector<Json> rows(envelope["trace"].begin(), envelope["trace"].end());
    std::ranges::sort(rows, {}, [](const Json& row) { return row["unit"].get<std::string>(); });
    for (const Json& row : rows) {
        const std::string status = row["status"];
        out += row["name"].get<std::string>() + (status == "succeeded" ? "" : ":" + status) + (row.contains("error") ? ":" + row["error"]["kind"].get<std::string>() : "") + " ";
    }
    return out;
}
Json result_of(const Json& envelope, const std::string& unit) {
    for (const Json& row : envelope["trace"]) {
        if (row["name"] == unit) return row.value("result", Json(nullptr));
    }
    return nullptr;
}

} // namespace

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
