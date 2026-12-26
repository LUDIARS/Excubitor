// Domain: service-chain
// A service started, restarted or stopped from a screen as a chain (spec/feature/service-chain.md): what HTTPS answers, how
// the supervisor's units become the chain's, and what becomes of it when the supervisor refuses, goes away or is waited for.
// Then several at once, tier by tier.
#include "backend/chain_routes.hpp"
#include "backend/control_routes.hpp"
#include "backend/hub_routes.hpp"
#include "backend/launch_routes.hpp"
#include "backend/project_view.hpp"
#include "chain/service_launch.hpp"
#include "chain/service_lifecycle.hpp"
#include "db/excubitor_schema.hpp"
#include "support/fake_supervisor.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>
#include <portus/chain_message.hpp>

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>

using namespace excubitor;
using lapilli::Json;
namespace be = excubitor::backend;
namespace lc = excubitor::local_control;

namespace {

constexpr const char* kControl = "/api/v1/services/alpha/control";

Json parse(const std::string& text) { return lapilli::json::parse(text); }

using test::Supervisor;

/** The routes as the backend has them, on a database that stays. */
struct Backend {
    explicit Backend(db::SharedDatabase& database, Supervisor& supervisor, const std::string& home, const std::string& services = "") : ledger(database) {
        catalog.set(Json{{"services", parse(!services.empty() ? services : R"([{"code":"alpha","name":"Alpha","runtime":"node","cwd":"/nowhere"},
                                                {"code":"off","name":"Off","runtime":"node","disabled":true},
                                                {"code":"excubitor","name":"Excubitor","runtime":"node"}])")}});
        const auto log = [](int, const std::string&, const Json&) {};
        chain::ServiceChainsDeps chain_deps;
        chain_deps.ledger = &ledger;
        chain_deps.lock = &lock;
        chain_deps.send = [this](const portus::ChainOutgoing& frame) { http.send(frame); };
        chain_deps.release = [](const portus::ChainDestination&) {};
        chain_deps.stop_units = [](const portus::ChainKey&, const std::vector<std::string>&) {};
        chain_deps.now_ms = [] { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); };
        chain_deps.log = log;
        chain_deps.options.max_body_bytes = portus::kChainJsonMaxEnvelopeBytes;
        auto operations = chain::service_operations();
        std::ranges::move(chain::launch_operations(), std::back_inserter(operations));
        chains = std::make_unique<chain::ServiceChains>(std::move(chain_deps), operations);
        chains->start();
        http.use(*chains);
        chain::ServiceLifecycleDeps deps;
        deps.request = [&supervisor](const lc::UnitRequest& request, const std::function<void(const Json&)>& units, const lc::ClientOptions& options) { return supervisor(request, units, options); };
        deps.log = log;
        deps.retry_delay = std::chrono::milliseconds(10);
        deps.retries = 3;
        lifecycle = std::make_unique<chain::ServiceLifecycle>(*chains, std::move(deps));
        launch = std::make_unique<chain::ServiceLaunch>(*chains, *lifecycle);
        env.set("HOME", home);
        env.set("EXCUBITOR_CONFIG_PATH", home + "/config.enc");
        service_env = std::make_unique<supervisor::ServiceEnv>(env, home, log);
        be::ApiRouterOptions options;
        options.log = log;
        options.new_id = [] { return std::string("id"); };
        options.now_ms = [] { return 0LL; };
        router = std::make_unique<be::ApiRouter>(options);
        be::add_chain_routes(*router, http);
        be::add_control_routes(*router, {&catalog, &control, &database, [] {}, log, &http, lifecycle.get()});
        be::LaunchRoutesDeps launch_deps;
        launch_deps.catalog = &catalog;
        launch_deps.control = &control;
        launch_deps.database = &database;
        launch_deps.service_env = service_env.get();
        launch_deps.now_ms = [] { return 0LL; };
        launch_deps.log = log;
        launch_deps.chains = &http;
        launch_deps.launch = launch.get();
        be::add_launch_routes(*router, launch_deps);
    }
    ~Backend() {
        lifecycle->stop();
        chains->stop();
    }
    Backend(const Backend&) = delete;
    Backend& operator=(const Backend&) = delete;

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
    /** Reads chain c-1 until `done`. */
    Json until(const std::function<bool(const Json&)>& done, const std::string& chain = "c-1") {
        Json last;
        for (int i = 0; i < 1000; ++i) {
            last = parse(call("GET", "/api/chains/" + chain + "/1", "", "afterSeq=0").body);
            if (done(last)) return last;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        LAPILLI_CHECK(false);
        return last;
    }
    Json ended(const std::string& chain = "c-1") {
        return until([](const Json& envelope) { return envelope.value("chainState", "") != "pending"; }, chain);
    }

    be::CatalogState catalog;
    chain::HttpChains http;
    chain::ChainLedger ledger;
    chain::LedgerLock lock{":memory:"};
    std::unique_ptr<chain::ServiceChains> chains;
    std::unique_ptr<chain::ServiceLifecycle> lifecycle;
    std::unique_ptr<chain::ServiceLaunch> launch;
    test::FakeEnv env;
    std::unique_ptr<supervisor::ServiceEnv> service_env;
    lc::ServiceAdapter control{[](const lc::RequestInput&, const lc::ClientOptions&) -> Json { throw std::runtime_error("connect ENOENT /nowhere"); }};
    std::unique_ptr<be::ApiRouter> router;
};

struct Fixture {
    test::TempDir dir;
    std::unique_ptr<db::SharedDatabase> database;
    Supervisor supervisor;
    std::unique_ptr<Backend> backend;

    explicit Fixture(const std::function<std::string(const std::string&)>& services = [](const std::string&) { return std::string(); }) {
        const std::string path = dir.file("excubitor.sqlite");
        {
            db::Database create(path, true);
            db::ensure_excubitor_schema(create);
        }
        database = std::make_unique<db::SharedDatabase>(path);
        backend = std::make_unique<Backend>(*database, supervisor, dir.str(), services(dir.str()));
    }
};

std::string start_body(const std::string& chain = "c-1", const std::string& action = "start") {
    return R"({"ctx":{"chain":")" + chain + R"(","call":"1","unitLimit":64,"waitMs":20},"action":")" + action + R"("})";
}

const Json* unit(const Json& envelope, const std::string& name) {
    for (const auto& each : envelope.at("trace")) {
        if (each.at("name") == name) return &each;
    }
    return nullptr;
}

/** The unit that stands for the whole. */
const Json& root(const Json& envelope) {
    for (const auto& each : envelope.at("trace")) {
        if (each.at("unit") == "1") return each;
    }
    throw std::runtime_error("no root unit");
}

std::string error_kind(const Json& envelope) { return root(envelope).at("error").value("kind", ""); }
std::string code_of(const be::LocalResponse& response) { return parse(response.body).at("error").value("code", ""); }

const char* const kPlan = R"([{"name":"check","status":"succeeded","effect":"none","result":{"code":"alpha","running":false,"git_hash":"abc","will_build":false}},
                              {"name":"prepare-env","status":"running"},{"name":"spawn","status":"accepted"},{"name":"health-check","status":"accepted"}])";

} // namespace

LAPILLI_TEST("service chain: a start is answered at once and read unit by unit until it ends") {
    Fixture fixture;
    const auto first = fixture.backend->call("POST", kControl, start_body());
    LAPILLI_CHECK_EQ(first.status, 200);
    const Json pending = parse(first.body);
    LAPILLI_CHECK_EQ(pending.at("chainState").get<std::string>(), std::string("pending"));
    LAPILLI_CHECK_EQ(root(pending).at("name").get<std::string>(), std::string("service-start"));

    const auto asked = fixture.supervisor.requests(1);
    LAPILLI_CHECK_EQ(asked.at(0).code + " " + asked.at(0).action + " " + asked.at(0).actor, std::string("alpha start tester"));
    LAPILLI_CHECK(!asked.at(0).built);
    fixture.supervisor.tell(kPlan);
    const Json planned = fixture.backend->until([](const Json& envelope) { return envelope.at("trace").size() == 5; });
    LAPILLI_CHECK_EQ((*unit(planned, "prepare-env")).at("status").get<std::string>(), std::string("running"));
    LAPILLI_CHECK_EQ((*unit(planned, "spawn")).at("status").get<std::string>(), std::string("accepted"));
    LAPILLI_CHECK_EQ((*unit(planned, "check")).at("result").at("gitHash").get<std::string>(), std::string("abc"));

    fixture.supervisor.tell(R"([{"name":"prepare-env","status":"succeeded","effect":"none"},{"name":"spawn","status":"succeeded","effect":"committed","result":{"pid":42}},{"name":"health-check","status":"running"}])");
    fixture.supervisor.tell(R"({"state":"completed","payload":{"kind":"service-operation","value":{"code":"alpha","action":"start","changed":true,"running":true,"pid":42,"git_hash":"abc","health":"ok",
                                "units":[{"name":"health-check","status":"succeeded","effect":"none","result":{"health":"ok","checks":2,"checked_at":5}}]}}})");
    const Json done = fixture.backend->ended();
    LAPILLI_CHECK_EQ(done.at("chainState").get<std::string>(), std::string("succeeded"));
    LAPILLI_CHECK_EQ(done.at("data").at("gitHash").get<std::string>(), std::string("abc"));
    LAPILLI_CHECK(!done.at("data").contains("units"));
    LAPILLI_CHECK_EQ((*unit(done, "health-check")).at("result").at("checkedAt").get<int>(), 5);
    for (const auto& each : done.at("trace")) LAPILLI_CHECK_EQ(each.at("status").get<std::string>(), std::string("succeeded"));
}

LAPILLI_TEST("service chain: the same request is done once, also after a restart; another one with its id is refused") {
    Fixture fixture;
    (void)fixture.backend->call("POST", kControl, start_body());
    (void)fixture.supervisor.requests(1);
    LAPILLI_CHECK_EQ(fixture.backend->call("POST", kControl, start_body()).status, 200);
    const auto conflict = fixture.backend->call("POST", kControl, start_body("c-1", "restart"));
    LAPILLI_CHECK_EQ(conflict.status, 409);
    LAPILLI_CHECK_EQ(code_of(conflict), std::string("CHAIN_CONFLICT"));
    LAPILLI_CHECK_EQ(fixture.supervisor.requests(1).size(), std::size_t(1));

    fixture.backend.reset();
    fixture.backend = std::make_unique<Backend>(*fixture.database, fixture.supervisor, fixture.dir.str());
    // Gone from the catalog meanwhile: what was asked before is still known.
    fixture.backend->catalog.set(Json{{"services", Json::array()}});
    const auto again = fixture.backend->call("POST", kControl, start_body());
    LAPILLI_CHECK_EQ(again.status, 200);
    const Json ended = fixture.backend->ended();
    LAPILLI_CHECK_EQ(ended.at("chainState").get<std::string>(), std::string("failed"));
    LAPILLI_CHECK_EQ(error_kind(ended), std::string("interrupted"));
    LAPILLI_CHECK_EQ(fixture.supervisor.requests(1).size(), std::size_t(1));
}

LAPILLI_TEST("service chain: a failed unit ends the chain and leaves the rest out") {
    Fixture fixture;
    (void)fixture.backend->call("POST", kControl, start_body());
    fixture.supervisor.tell(R"({"state":"failed","error":{"code":"CONTROL_FAILED","message":"no"},"payload":{"kind":"service-operation","value":{"code":"alpha","action":"start","changed":false,"units":[
        {"name":"check","status":"succeeded","effect":"none"},{"name":"prepare-env","status":"failed","effect":"none","error":{"kind":"secret-missing","retryable":false}},
        {"name":"spawn","status":"skipped"},{"name":"health-check","status":"skipped"}]}}})");
    const Json done = fixture.backend->ended();
    LAPILLI_CHECK_EQ(done.at("chainState").get<std::string>(), std::string("failed"));
    LAPILLI_CHECK_EQ((*unit(done, "prepare-env")).at("error").at("kind").get<std::string>(), std::string("secret-missing"));
    LAPILLI_CHECK(unit(done, "spawn") != nullptr);
    LAPILLI_CHECK_EQ((*unit(done, "spawn")).at("status").get<std::string>(), std::string("skipped"));
    LAPILLI_CHECK_EQ((*unit(done, "health-check")).at("status").get<std::string>(), std::string("skipped"));
}

LAPILLI_TEST("service chain: why the supervisor did not begin") {
    Fixture fixture;
    const auto refused = [&](const std::string& chain, const std::string& step) {
        (void)fixture.backend->call("POST", kControl, start_body(chain));
        fixture.supervisor.tell(step);
        const Json done = fixture.backend->ended(chain);
        return error_kind(done) + " " + root(done).at("effect").get<std::string>() + (root(done).at("error").at("retryable").get<bool>() ? " again" : "");
    };
    LAPILLI_CHECK_EQ(refused("a", R"({"state":"failed","error":{"code":"SERVICE_BUSY","message":""}})"), std::string("service-busy none again"));
    LAPILLI_CHECK_EQ(refused("b", R"({"state":"failed","error":{"code":"INVALID_REQUEST","message":""}})"), std::string("supervisor-outdated none"));
    LAPILLI_CHECK_EQ(refused("c", R"({"state":"failed","error":{"code":"OPERATION_FAILED","message":""}})"), std::string("supervisor-failed unknown"));
    LAPILLI_CHECK_EQ(refused("d", R"({"throw":"connect ENOENT /nowhere"})"), std::string("supervisor-unavailable none again"));
}

LAPILLI_TEST("service chain: a lost connection is taken up again under the same name") {
    Fixture fixture;
    (void)fixture.backend->call("POST", kControl, start_body("c-1", "stop"));
    fixture.supervisor.tell(R"([{"name":"check","status":"running"}])");
    fixture.supervisor.tell(R"({"throw":"local-control connection closed before a response was received"})");
    fixture.supervisor.tell(R"({"throw":"connect ECONNREFUSED"})");
    fixture.supervisor.tell(R"({"state":"completed","payload":{"kind":"service-operation","value":{"code":"alpha","action":"stop","changed":false,"units":[{"name":"check","status":"succeeded","effect":"none"}]}}})");
    LAPILLI_CHECK_EQ(fixture.backend->ended().at("chainState").get<std::string>(), std::string("succeeded"));
    const auto asked = fixture.supervisor.requests(3);
    LAPILLI_CHECK_EQ(asked.size(), std::size_t(3));
    LAPILLI_CHECK_EQ(asked.front().operation_id, asked.back().operation_id);

    (void)fixture.backend->call("POST", kControl, start_body("c-2"));
    for (int i = 0; i < 4; ++i) fixture.supervisor.tell(R"({"throw":"local-control connection closed before a response was received"})");
    const Json lost = fixture.backend->ended("c-2");
    LAPILLI_CHECK_EQ(error_kind(lost) + " " + root(lost).at("effect").get<std::string>(), std::string("interrupted unknown"));
}

LAPILLI_TEST("service chain: what is refused before a chain is made") {
    Fixture fixture;
    const auto refused = [&](const std::string& code, const std::string& body) {
        const auto response = fixture.backend->call("POST", "/api/v1/services/" + code + "/control", body);
        return std::to_string(response.status) + " " + code_of(response);
    };
    LAPILLI_CHECK_EQ(refused("none", start_body()), std::string("404 not_found"));
    LAPILLI_CHECK_EQ(refused("off", start_body()), std::string("400 service_disabled"));
    LAPILLI_CHECK_EQ(refused("excubitor", start_body()), std::string("409 use_excubitor_target"));
    LAPILLI_CHECK_EQ(refused("alpha", start_body("c-1", "fly")), std::string("400 invalid_body"));
    LAPILLI_CHECK_EQ(refused("alpha", R"({"ctx":{"chain":"c-1","call":"1","unitLimit":64},"action":"start","more":1})"), std::string("400 invalid_body"));
    LAPILLI_CHECK_EQ(refused("alpha", R"({"ctx":{"chain":"?","call":"1","unitLimit":64},"action":"start"})"), std::string("400 CHAIN_INVALID_ARGUMENT"));
    LAPILLI_CHECK_EQ(fixture.backend->call("GET", "/api/chains/c-1/1", "", "afterSeq=0").status, 404);
    LAPILLI_CHECK_EQ(fixture.backend->call("GET", "/api/chains/c-1/1", "", "afterSeq=x").status, 400);
    // Without a ctx nothing changed: the supervisor of the old call is away.
    LAPILLI_CHECK_EQ(fixture.backend->call("POST", kControl, R"({"action":"start"})").status, 503);
    // A disabled service can still be stopped.
    LAPILLI_CHECK_EQ(fixture.backend->call("POST", "/api/v1/services/off/control", start_body("c-9", "stop")).status, 200);
    LAPILLI_CHECK_EQ(fixture.supervisor.requests(1).at(0).code, std::string("off"));
    const auto cancel = fixture.backend->call("POST", "/api/chains/c-9/1/cancel", R"({"cancelId":"x-1","reason":"user-request"})");
    LAPILLI_CHECK_EQ(code_of(cancel), std::string("CHAIN_CANCEL_UNSUPPORTED"));
}

namespace {

/** Services in folders of their own under `dir`, but for those that share one. */
std::string fleet(const std::string& dir) {
    const auto service = [&](const std::string& code, const std::string& folder, const std::string& more = "") {
        std::filesystem::create_directories(dir + "/" + folder);
        return R"({"code":")" + code + R"(","name":")" + code + R"(","runtime":"node","cwd":)" + lapilli::json::stringify(Json(dir + "/" + folder)) + more + "}";
    };
    return "[" + service("app", "app", R"(,"depends_on":["cernere"])") + "," + service("cernere", "cernere") + "," + service("web", "web", R"(,"build_command":"make")") + "," +
           service("off", "off", R"(,"disabled":true)") + R"(,{"code":"gone","name":"gone","runtime":"node","cwd":"/nowhere/at/all"}])";
}

Json operation_answer(const lc::UnitRequest& request, bool ok) {
    const Json units = ok ? parse(R"([{"name":"check","status":"succeeded","effect":"none"},{"name":"spawn","status":"succeeded","effect":"committed"}])")
                          : parse(R"([{"name":"check","status":"succeeded","effect":"none"},{"name":"spawn","status":"failed","effect":"none","error":{"kind":"port-in-use","retryable":false}}])");
    return Json{{"state", ok ? "completed" : "failed"}, {"payload", Json{{"kind", "service-operation"}, {"value", Json{{"code", request.code}, {"action", request.action}, {"changed", ok}, {"units", units}}}}}};
}

std::string launch_body(const std::string& codes, const std::string& chain = "c-1", int limit = 256) {
    return R"({"ctx":{"chain":")" + chain + R"(","call":"1","unitLimit":)" + std::to_string(limit) + R"(,"waitMs":20},"codes":)" + codes + "}";
}

std::vector<std::string> keys(const Json& envelope, const std::string& name) {
    std::vector<std::string> out;
    for (const auto& each : envelope.at("trace")) {
        if (each.at("name") == name) out.push_back(each.at("key").get<std::string>() + ":" + each.at("status").get<std::string>());
    }
    std::ranges::sort(out);
    return out;
}

std::string results(const Json& envelope) {
    std::string out;
    for (const auto& each : envelope.at("data").at("results")) {
        out += each.at("code").get<std::string>() + "=" + (each.at("ok").get<bool>() ? "ok" : each.at("reason").get<std::string>()) + (each.at("skipped").get<bool>() ? "(skipped) " : " ");
    }
    return out;
}

} // namespace

LAPILLI_TEST("launch chain: tier by tier, and one that fails keeps no other from its turn") {
    Fixture fixture(fleet);
    fixture.supervisor.answer = [](const lc::UnitRequest& request) { return operation_answer(request, request.code != "app"); };
    LAPILLI_CHECK_EQ(fixture.backend->call("POST", "/api/v1/launch/start", launch_body(R"(["app","web","off","gone"])")).status, 200);
    const Json done = fixture.backend->ended();
    LAPILLI_CHECK_EQ(error_kind(done) + " " + root(done).at("effect").get<std::string>(), std::string("some-not-started partial"));
    LAPILLI_CHECK_EQ(results(done), std::string("cernere=ok app=port-in-use web=ok off=disabled(skipped) gone=not-ready(skipped) "));
    LAPILLI_CHECK(keys(done, "tier") == std::vector<std::string>({"cernere:succeeded", "others:failed"}));
    LAPILLI_CHECK(keys(done, "service") == std::vector<std::string>({"app:failed", "cernere:succeeded", "web:succeeded"}));
    LAPILLI_CHECK_EQ(unit(done, "preflight")->at("result").at("notReady").size(), std::size_t(2));
    // Its own steps stand below each service.
    LAPILLI_CHECK_EQ(std::ranges::count_if(done.at("trace"), [](const Json& each) { return each.at("name") == "spawn"; }), 3);
    const auto asked = fixture.supervisor.requests(3);
    LAPILLI_CHECK_EQ(asked.at(0).code + " " + asked.at(0).actor, std::string("cernere tester"));

    // The same request again starts nothing, whatever became of the catalog.
    fixture.backend->catalog.set(Json{{"services", Json::array()}});
    LAPILLI_CHECK_EQ(results(parse(fixture.backend->call("POST", "/api/v1/launch/start", launch_body(R"(["app","web","off","gone"])")).body)), results(done));
    LAPILLI_CHECK_EQ(fixture.supervisor.requests(3).size(), std::size_t(3));
}

LAPILLI_TEST("launch chain: stops in the other order, only what was named") {
    Fixture fixture(fleet);
    fixture.supervisor.answer = [](const lc::UnitRequest& request) { return operation_answer(request, true); };
    (void)fixture.backend->call("POST", "/api/v1/launch/stop", launch_body(R"(["cernere","app"])"));
    const Json done = fixture.backend->ended();
    LAPILLI_CHECK_EQ(done.at("chainState").get<std::string>() + " " + results(done), std::string("succeeded app=ok cernere=ok "));
    const auto asked = fixture.supervisor.requests(2);
    LAPILLI_CHECK_EQ(asked.at(0).code + " " + asked.at(0).action, std::string("app stop"));
    LAPILLI_CHECK(unit(done, "preflight") == nullptr);
}

LAPILLI_TEST("launch chain: side by side within a tier, two builds at most, one at a time on a checkout") {
    const auto many = [](bool builds, bool checkout) {
        return [builds, checkout](const std::string& dir) {
            if (checkout) {
                std::filesystem::create_directories(dir + "/.git");
                lapilli::fs::write_file(lapilli::fs::from_utf8(dir + "/.git/HEAD"), "ref: refs/heads/main\n", true);
            }
            std::string out;
            for (int i = 0; i < 6; ++i) {
                out += (i == 0 ? "[" : ",") + std::string(R"({"code":"s)") + std::to_string(i) + R"(","name":"s","runtime":"node",)" + (builds ? R"("build_command":"make",)" : "") +
                       R"("cwd":)" + lapilli::json::stringify(Json(dir)) + "}";
            }
            return out + "]";
        };
    };
    const auto most = [&](bool builds, bool checkout) {
        Fixture fixture(many(builds, checkout));
        fixture.supervisor.answer = [](const lc::UnitRequest& request) {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            return operation_answer(request, true);
        };
        (void)fixture.backend->call("POST", "/api/v1/launch/start", launch_body(R"(["s0","s1","s2","s3","s4","s5"])"));
        const auto second = fixture.backend->call("POST", "/api/v1/launch/start", launch_body(R"(["s0"])", "c-2"));
        LAPILLI_CHECK_EQ(std::to_string(second.status) + " " + code_of(second), std::string("409 launch_busy"));
        LAPILLI_CHECK_EQ(fixture.backend->ended().at("chainState").get<std::string>(), std::string("succeeded"));
        return fixture.supervisor.most();
    };
    LAPILLI_CHECK_EQ(most(true, false), 2);
    LAPILLI_CHECK_EQ(most(false, true), 1);
    LAPILLI_CHECK(most(false, false) > 2);
}

LAPILLI_TEST("launch chain: with little room a service is one unit, and with none the request is refused") {
    Fixture fixture(fleet);
    fixture.supervisor.answer = [](const lc::UnitRequest& request) { return operation_answer(request, request.code != "web"); };
    (void)fixture.backend->call("POST", "/api/v1/launch/start", launch_body(R"(["app","web"])", "c-1", 7));
    const Json done = fixture.backend->ended();
    LAPILLI_CHECK_EQ(results(done), std::string("cernere=ok app=ok web=port-in-use "));
    LAPILLI_CHECK(unit(done, "spawn") == nullptr);
    for (const auto& each : done.at("trace")) {
        if (each.at("name") == "service" && each.at("key") == "web") LAPILLI_CHECK_EQ(each.at("error").at("kind").get<std::string>(), std::string("port-in-use"));
    }
    const auto refused = fixture.backend->call("POST", "/api/v1/launch/start", launch_body(R"(["app","web"])", "c-2", 6));
    LAPILLI_CHECK_EQ(std::to_string(refused.status) + " " + code_of(refused), std::string("400 too_many_services"));
    LAPILLI_CHECK_EQ(code_of(fixture.backend->call("POST", "/api/v1/launch/start", launch_body(R"("app")", "c-3"))), std::string("invalid_body"));
}

LAPILLI_TEST("what this site does with a service: its own word on autostart, and the port the catalog says") {
    const Json services = Json::array({Json{{"code", "a"}, {"autostart", true}}, Json{{"code", "b"}, {"autostart", true}}, Json{{"code", "c"}}});
    be::PlanInput input;
    input.autostart_prefs = {{"b", false}, {"c", true}};
    std::string seen;
    for (const Json& project : be::plan_projects(services, input)) {
        for (const Json& each : project["services"]) seen += each["code"].get<std::string>() + ":" + each["autostart"].dump() + ":" + each["autostart_pref"].dump() + " ";
    }
    LAPILLI_CHECK_EQ(seen, std::string("a:true:null b:false:false c:true:true "));

    const test::TempDir dir;
    {
        db::Database created(dir.file("excubitor.sqlite"), true);
        db::ensure_excubitor_schema(created);
        created.exec("INSERT INTO hosts (id, hostname, name) VALUES ('h', 'pc', 'pc')");
        created.exec(R"(INSERT INTO services (id, code, name, catalog_snapshot) VALUES ('1', 'moved', 'M', '{"port":17880}'), ('2', 'seen', 'S', '{}'), ('3', 'new', 'N', '{}'))");
        created.exec("INSERT INTO service_instances (id, service_id, host_id, state, port) VALUES ('i', '1', 'h', 'running', 3000), ('j', '2', 'h', 'running', 3001)");
    }
    db::SharedDatabase database(dir.file("excubitor.sqlite"));
    be::ApiRouter router(be::ApiRouterOptions{{}, {}, [](int, const std::string&, const Json&) {}, [] { return std::string("id"); }, [] { return 0LL; }});
    be::add_hub_routes(router, database, [] { return std::string("1"); });
    be::LocalRequest request;
    request.method = "GET";
    request.target = request.path = "/api/hub/services";
    request.headers = {{"Host", "127.0.0.1:17332"}};
    std::string ports;
    const Json told = lapilli::json::parse(router.handle(request).value().body);
    for (const Json& each : told["services"]) ports += each["code"].get<std::string>() + ":" + each["port"].dump() + " ";
    LAPILLI_CHECK_EQ(ports, std::string("moved:17880 new:null seen:3001 "));
}
