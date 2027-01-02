// Domain: http-api
// Stage 5c-1: the routes that change services, over a made-up supervisor: what they ask it, how they
// answer without one, the launcher, the project cards and the catalog editor (src/index.ts,
// src/launch/*.test.ts, src/catalog/editor.test.ts). The whole answers are compared with Node's in
// native/tests/parity/backend-parity.mjs.
#include "backend/control_routes.hpp"
#include "backend/discovery.hpp"
#include "backend/launch_routes.hpp"
#include "backend/project_view.hpp"
#include "catalog/editor.hpp"
#include "common/background_job.hpp"
#include "common/body_reader.hpp"
#include "db/excubitor_schema.hpp"
#include "support/test_support.hpp"

#include <lapilli/test/check.hpp>

#include <thread>

using namespace excubitor;
using lapilli::Json;
namespace be = excubitor::backend;
namespace lc = excubitor::local_control;

namespace {

Json parse(const std::string& text) { return lapilli::json::parse(text); }

struct Asked {
    lc::RequestInput input;
    std::optional<std::chrono::milliseconds> timeout;
};

/** The routes over an empty database and a supervisor that answers `answer`. */
struct Fixture {
    test::TempDir dir;
    test::FakeEnv env;
    be::CatalogState catalog;
    std::vector<Asked> asked;
    std::function<Json(const lc::RequestInput&)> answer = [](const lc::RequestInput&) -> Json { throw std::runtime_error("connect ENOENT /nowhere"); };
    lc::ServiceAdapter control{[this](const lc::RequestInput& input, const lc::ClientOptions& options) {
        asked.push_back({input, options.timeout});
        return answer(input);
    }};
    std::unique_ptr<db::SharedDatabase> database;
    std::unique_ptr<monitor::DowntimeReader> downtime;
    std::unique_ptr<supervisor::ServiceEnv> service_env;
    std::vector<std::string> logs;
    int docker_syncs = 0;
    std::vector<std::string> reloads;
    std::unique_ptr<be::ApiRouter> router;

    explicit Fixture(const std::string& services = R"([{"code":"alpha","name":"Alpha","runtime":"node","cwd":"/nowhere"},
                                                       {"code":"off","name":"Off","runtime":"node","disabled":true},
                                                       {"code":"phone","name":"Phone","runtime":"android"}])") {
        catalog.set(Json{{"services", parse(services)}});
        const std::string path = dir.file("excubitor.sqlite");
        {
            db::Database create(path, true);
            db::ensure_excubitor_schema(create);
        }
        database = std::make_unique<db::SharedDatabase>(path);
        env.set("HOME", dir.str());
        env.set("EXCUBITOR_CONFIG_PATH", dir.file("config.enc"));
        service_env = std::make_unique<supervisor::ServiceEnv>(env, dir.str(), [](int, const std::string&, const Json&) {});
        be::ApiRouterOptions options;
        options.log = [](int, const std::string&, const Json&) {};
        options.new_id = [] { return std::string("id"); };
        options.now_ms = [] { return 0LL; };
        router = std::make_unique<be::ApiRouter>(options);
        const auto log = [this](int, const std::string& message, const Json& fields) { logs.push_back(message + " " + lapilli::json::stringify(fields)); };
        be::add_control_routes(*router, {&catalog, &control, database.get(), [this] { ++docker_syncs; }, log});
        be::LaunchRoutesDeps launch;
        launch.catalog = &catalog;
        launch.control = &control;
        launch.database = database.get();
        launch.service_env = service_env.get();
        launch.fragments = [this] {
            catalog::FragmentContext context;
            context.env = &env;
            context.cwd = dir.str();
            context.ars_root = dir.str();
            return context;
        };
        launch.reload_catalog = [this](const std::string& reason) { reloads.push_back(reason); };
        launch.now_ms = [] { return 1000LL; };
        launch.log = log;
        launch.tier_gap = std::chrono::milliseconds(0);
        be::add_launch_routes(*router, launch);
    }

    be::LocalResponse call(const std::string& method, const std::string& path, const std::string& body = "") {
        be::HttpRequest request;
        request.method = method;
        request.path = path;
        request.headers = {{"host", "127.0.0.1:17332"}, {"content-type", "application/json"}, {"x-excubitor-actor", "tester"}};
        request.body = body;
        auto response = router->handle(request);
        LAPILLI_CHECK(response.has_value());
        return response ? std::move(*response) : be::LocalResponse{};
    }
};

Json completed(const Json& payload) {
    return Json{{"protocol_version", 1}, {"operation_id", "op"}, {"ok", true}, {"state", "completed"}, {"payload", payload}};
}

} // namespace

LAPILLI_TEST("body reader: flatten() as zod writes it") {
    fields::BodyReader wrong(parse(R"({"a":"x","n":1.5,"t":"long","l":["a",1],"z":null,"more":1,"even":2})"));
    LAPILLI_CHECK(!wrong.choice("a", {"start", "stop"}));
    LAPILLI_CHECK(!wrong.optional_integer("n"));
    (void)wrong.optional_text("t", {false, std::nullopt, 3});
    (void)wrong.texts("l");
    LAPILLI_CHECK(!wrong.boolean("absent"));
    LAPILLI_CHECK(wrong.nullable_text("z").present);
    wrong.strict({"a", "n", "t", "l", "z"});
    LAPILLI_CHECK_EQ(lapilli::json::stringify(wrong.flatten()),
                     std::string(R"json({"formErrors":["Unrecognized key(s) in object: 'more', 'even'"],"fieldErrors":{"a":["Invalid enum value. Expected 'start' | 'stop', received 'x'"],"n":["Expected integer, received float"],"t":["String must contain at most 3 character(s)"],"l":["Expected string, received number"],"absent":["Required"]}})json"));
    fields::BodyReader list(parse("[]"));
    LAPILLI_CHECK(!list.optional_text("a"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(list.flatten()), std::string(R"({"formErrors":["Expected object, received array"],"fieldErrors":{}})"));
}

LAPILLI_TEST("service adapter: a missing supervisor and a refusal keep the result's shape") {
    LAPILLI_CHECK(lc::is_unavailable("connect ENOENT /tmp/x.sock"));
    LAPILLI_CHECK(lc::is_unavailable("local-control request timed out after 5000ms"));
    LAPILLI_CHECK(lc::is_unavailable("local-control connection closed before a response was received"));
    LAPILLI_CHECK(!lc::is_unavailable("connect EACCES /tmp/ENOENT"));
    Fixture f;
    LAPILLI_CHECK_EQ(lapilli::json::stringify(f.control.control("alpha", "stop", "a")),
                     std::string(R"({"ok":false,"stdout":"","stderr":"connect ENOENT /nowhere","exit_code":-1,"command":"excubitorctl service alpha stop","local_control_error":"unavailable"})"));
    f.answer = [](const lc::RequestInput&) { return parse(R"({"ok":false,"state":"failed","error":{"code":"x","message":"unknown service"}})"); };
    const Json refused = f.control.emergency("alpha", "claude-port-fix", "a", std::nullopt, std::string("why"));
    LAPILLI_CHECK_EQ(refused["stderr"], Json("unknown service"));
    LAPILLI_CHECK_EQ(refused["local_control_error"], Json("invalid_response"));
    LAPILLI_CHECK_EQ(f.asked.back().input.prompt.value_or(""), std::string("why"));
}

LAPILLI_TEST("service control: what the caller has built is not built again, unless the supervisor is too old for that") {
    Fixture f;
    const std::string done = R"({"kind":"control-result","value":{"ok":true,"stdout":"back","stderr":"","exit_code":0,"command":"c"}})";
    f.answer = [&done](const lc::RequestInput&) { return completed(parse(done)); };
    LAPILLI_CHECK_EQ(f.call("POST", "/api/v1/services/alpha/control", R"({"action":"restart","build":"never"})").status, 200);
    LAPILLI_CHECK(f.asked.size() == 1 && f.asked[0].input.built);
    for (const char* body : {R"({"action":"restart"})", R"({"action":"restart","build":"auto"})", R"({"action":"stop","build":"never"})"}) {
        LAPILLI_CHECK_EQ(f.call("POST", "/api/v1/services/alpha/control", body).status, 200);
        LAPILLI_CHECK(!f.asked.back().input.built);
    }
    f.asked.clear();
    LAPILLI_CHECK_EQ(f.call("POST", "/api/v1/services/alpha/control", R"({"action":"restart","build":"no"})").status, 400);
    LAPILLI_CHECK(f.asked.empty());
    f.answer = [&done](const lc::RequestInput& input) {
        return input.built ? parse(R"({"ok":false,"state":"failed","error":{"code":"INVALID_REQUEST","message":"Unrecognized key(s) in object: 'build'"}})") : completed(parse(done));
    };
    LAPILLI_CHECK_EQ(f.control.control("alpha", "restart", "a", true)["ok"], Json(true));
    LAPILLI_CHECK_EQ(f.asked.size(), std::size_t{2});
}

LAPILLI_TEST("service control: asks the supervisor, passes its result on, and looks at the containers again") {
    Fixture f;
    f.answer = [](const lc::RequestInput&) {
        return completed(parse(R"({"kind":"control-result","value":{"ok":true,"stdout":"started","stderr":"","exit_code":0,"command":"node x","stdout_truncated":true}})"));
    };
    const auto started = f.call("POST", "/api/v1/services/alpha/control", R"({"action":"start"})");
    LAPILLI_CHECK_EQ(started.status, 200);
    LAPILLI_CHECK_EQ(started.body, std::string(R"({"ok":true,"action":"start","exit_code":0,"command":"node x","stdout":"started","stderr":"","stdout_truncated":true,"cli":"npm run ctl -- service alpha start --json"})"));
    LAPILLI_CHECK_EQ(f.asked.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(f.asked[0].input.actor, std::string("tester"));
    LAPILLI_CHECK(!f.asked[0].timeout.has_value());
    LAPILLI_CHECK_EQ(f.docker_syncs, 1);
    f.answer = [](const lc::RequestInput&) { return completed(parse(R"({"kind":"control-result","value":{"ok":false,"stdout":"","stderr":"no","exit_code":1,"command":"c"}})")); };
    LAPILLI_CHECK_EQ(f.call("POST", "/api/v1/services/alpha/control", R"({"action":"stop"})").status, 502);
    // A disabled service can only be stopped.
    LAPILLI_CHECK_EQ(f.call("POST", "/api/v1/services/off/control", R"({"action":"restart"})").status, 400);
    LAPILLI_CHECK_EQ(f.asked.size(), std::size_t{2});
}

LAPILLI_TEST("service control: a program of its own keeps its output and arguments to its log, the stage it failed at is told") {
    Fixture f(R"([{"code":"own","name":"Own","runtime":"native","exec":"/nowhere"}])");
    f.answer = [](const lc::RequestInput&) {
        return completed(parse(R"({"kind":"control-result","value":{"ok":false,"stdout":"printed","stderr":"printed","exit_code":-1,"command":"startup/executable","stdout_truncated":true}})"));
    };
    const auto failed = f.call("POST", "/api/v1/services/own/control", R"({"action":"start"})");
    LAPILLI_CHECK_EQ(std::to_string(failed.status) + " " + failed.body,
                     std::string(R"(502 {"ok":false,"action":"start","exit_code":-1,"command":"","stdout":"","stderr":"","startup_stage":"executable","cli":"npm run ctl -- service own start --json"})"));
}

LAPILLI_TEST("excubitor control: a restart is prepared, and committed only once the answer reached the client") {
    Fixture f;
    f.answer = [](const lc::RequestInput& input) {
        return Json{{"protocol_version", 1}, {"operation_id", input.operation_id.empty() ? "op-7" : input.operation_id}, {"ok", true}, {"state", "accepted"}};
    };
    auto lost = f.call("POST", "/api/v1/excubitor/control", R"({"action":"restart"})");
    LAPILLI_CHECK_EQ(lost.status, 202);
    LAPILLI_CHECK_EQ(lost.body, std::string(R"({"protocol_version":1,"operation_id":"op-7","ok":true,"state":"accepted","action":"restart"})"));
    lost.after(false);
    LAPILLI_CHECK_EQ(f.asked.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(f.asked[0].input.dispatch, std::string("prepare"));
    f.call("POST", "/api/v1/excubitor/control", R"({"action":"stop"})").after(true);
    LAPILLI_CHECK_EQ(f.asked.size(), std::size_t{3});
    LAPILLI_CHECK_EQ(f.asked[2].input.dispatch, std::string("commit"));
    LAPILLI_CHECK_EQ(f.asked[2].input.operation_id, std::string("op-7"));
    LAPILLI_CHECK_EQ(f.asked[2].input.action, std::string("stop"));
    // start is not deferred.
    LAPILLI_CHECK(!f.call("POST", "/api/v1/excubitor/control", R"({"action":"start"})").after);
    LAPILLI_CHECK_EQ(f.asked[3].input.dispatch, std::string("execute"));
}

LAPILLI_TEST("emergency: what was done is written to audit_log, also without a supervisor") {
    Fixture f;
    f.answer = [](const lc::RequestInput&) {
        return completed(Json{{"kind", "emergency-result"},
                              {"value", Json{{"ok", true}, {"action", "kill-port"}, {"code", "alpha"}, {"port", 4000}, {"pids", Json::array({7})},
                                             {"stdout", std::string(600, 'o')}, {"stderr", ""}}}});
    };
    const auto killed = f.call("POST", "/api/v1/services/alpha/emergency", R"({"action":"kill-port","port":4000,"prompt":""})");
    LAPILLI_CHECK_EQ(killed.status, 200);
    LAPILLI_CHECK_EQ(parse(killed.body)["cli"], Json("npm run ctl -- service alpha kill-port --json --port=4000"));
    LAPILLI_CHECK(!f.asked[0].input.prompt.has_value());
    const auto rows = f.database->with([](db::Database& db) { return db.all("SELECT actor, action, target_id, payload FROM audit_log"); });
    LAPILLI_CHECK_EQ(rows.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(db::as_text(rows[0][1]).value_or(""), std::string("service.emergency.kill-port"));
    const Json payload = parse(db::as_text(rows[0][3]).value_or(""));
    LAPILLI_CHECK_EQ(payload["pids"], Json::array({7}));
    LAPILLI_CHECK_EQ(payload["stdout_tail"].get<std::string>().size(), std::size_t{500});
}

LAPILLI_TEST("android status: only for that runtime") {
    Fixture f;
    f.answer = [](const lc::RequestInput&) { return completed(parse(R"({"kind":"service-status","code":"phone","runtime":"android","state":"running","running":true,"pid":null})")); };
    LAPILLI_CHECK_EQ(parse(f.call("GET", "/api/v1/services/phone/android-status").body)["state"], Json("running"));
    LAPILLI_CHECK_EQ(f.call("GET", "/api/v1/services/alpha/android-status").status, 400);
}

LAPILLI_TEST("launcher: the saved selection starts in tier order, what is not ready is skipped") {
    test::TempDir services;
    Fixture f("[" + std::string(R"({"code":"app","name":"App","runtime":"node","depends_on":["cernere"],"uses_corpus":true,"cwd":")") + services.str() + R"("},)" +
              R"({"code":"cernere","name":"Cernere","runtime":"node","cwd":")" + services.str() + R"("},)" +
              R"({"code":"corpus","name":"Corpus","runtime":"node","cwd":")" + services.str() + R"("},)" +
              R"({"code":"gone","name":"Gone","runtime":"node","cwd":"/nowhere/at/all"}])");
    LAPILLI_CHECK_EQ(f.call("PUT", "/api/v1/launch/profile", R"({"selection":["app","gone"]})").body,
                     std::string(R"({"ok":true,"profile":{"configured":true,"auto_launch":true,"selection":["app","gone"],"updated_at":1000}})"));
    f.answer = [](const lc::RequestInput& input) {
        return completed(Json{{"kind", "control-result"}, {"value", Json{{"ok", true}, {"stdout", "up " + input.target.code}, {"stderr", ""}, {"exit_code", 0}, {"command", "c"}}}});
    };
    const Json started = parse(f.call("POST", "/api/v1/launch/start", "{}").body);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(started["results"]),
                     std::string(R"([{"code":"cernere","ok":true,"skipped":false,"message":"up cernere"},{"code":"corpus","ok":true,"skipped":false,"message":"up corpus"},{"code":"app","ok":true,"skipped":false,"message":"up app"},{"code":"gone","ok":false,"skipped":true,"message":"preflight not ready"}])"));
    LAPILLI_CHECK_EQ(started["preflight"]["ok"], Json(false));
    LAPILLI_CHECK_EQ(started["preflight"]["services"][3]["checks"][0]["detail"], Json("cwd が存在しない: /nowhere/at/all"));
    f.asked.clear();
    (void)f.call("POST", "/api/v1/launch/stop", R"({"codes":["cernere","app"]})");
    LAPILLI_CHECK_EQ(f.asked[0].input.target.code + "," + f.asked[1].input.target.code, std::string("app,cernere"));
    LAPILLI_CHECK_EQ(f.asked[0].input.action, std::string("stop"));
}

LAPILLI_TEST("launcher: an override goes back to the catalog's value without losing the other one") {
    Fixture f;
    (void)f.call("PUT", "/api/v1/services/alpha/autostart-pref", R"({"autostart":true})");
    (void)f.call("PUT", "/api/v1/services/alpha/corpus-pref", R"({"uses_corpus":true})");
    LAPILLI_CHECK_EQ(f.call("PUT", "/api/v1/services/alpha/corpus-pref", R"({"uses_corpus":null})").body, std::string(R"({"ok":true,"code":"alpha","uses_corpus":null})"));
    const auto rows = f.database->with([](db::Database& db) { return db.all("SELECT uses_corpus, autostart FROM service_prefs WHERE code = 'alpha'"); });
    LAPILLI_CHECK(!db::as_integer(rows[0][0]).has_value());
    LAPILLI_CHECK_EQ(db::as_integer(rows[0][1]).value_or(0), std::int64_t{1});
}

LAPILLI_TEST("project cards: complete ones first, then the one seen last, then the name") {
    Fixture f;
    f.database->with([](db::Database& db) {
        db.exec("INSERT INTO hosts (id, hostname, name) VALUES ('h', 'pc', 'pc')");
        for (const char* code : {"a", "b", "c", "d"}) {
            db.run("INSERT INTO services (id, code, name, catalog_snapshot) VALUES (?1, ?1, ?1, '{}')", {std::string(code)});
            db.run("INSERT INTO service_instances (id, service_id, host_id, state, last_seen_at) VALUES (?1, ?1, 'h', 'running', ?2)",
                   {std::string(code), static_cast<std::int64_t>(std::string(code) == "b" ? 9 : 5)});
        }
        return true;
    });
    const Json plan = be::plan_projects(parse(R"([{"code":"c","name":"Zed","runtime":"node"},{"code":"a","name":"Able","runtime":"node"},{"code":"b","name":"b","runtime":"node"},
        {"code":"d","name":"D","runtime":"app","project_code":"dd","subdomain":"d","domain":"d.example"}])"), {});
    LAPILLI_CHECK_EQ(plan[3]["services"][0]["tier"], Json("local-app"));
    const Json view = f.database->with([&](db::Database& db) { return be::project_view(plan, db, {}); });
    std::string order;
    for (const Json& project : view) order += project["project_code"].get<std::string>() + " ";
    LAPILLI_CHECK_EQ(order, std::string("dd b a c "));
    LAPILLI_CHECK(!be::parse_tier_filter("x,").has_value());
    LAPILLI_CHECK_EQ(be::parse_tier_filter(" infra,x")->size(), std::size_t{1});
}

LAPILLI_TEST("catalog editor: only the service's own lines change, line ends kept") {
    const std::string text = "# keep\r\nservices:\r\n  - code: 'alpha'\r\n    name: Alpha\r\n    project_code: old\r\n    frontend_url: x\r\n  - code: beta\r\n    name: Beta\r\n";
    LAPILLI_CHECK_EQ(catalog::edit_catalog_text(text, "alpha", {{"project_code", "new"}, {"subdomain", "a-web"}, {"frontend_url", std::nullopt}, {"domain", "a-web${DOMAIN_ROOT}"}}),
                     std::string("# keep\r\nservices:\r\n  - code: 'alpha'\r\n    name: Alpha\r\n    domain: a-web${DOMAIN_ROOT}\r\n    project_code: new\r\n    subdomain: a-web\r\n  - code: beta\r\n    name: Beta\r\n"));
    LAPILLI_CHECK_EQ(catalog::edit_catalog_text("services:\n  - code: b\n    name: B\n", "b", {{"project_code", "with space"}}),
                     std::string("services:\n  - code: b\n    name: B\n    project_code: \"with space\"\n"));
    bool refused = false;
    try {
        (void)catalog::edit_catalog_text(text, "gamma", {});
    } catch (const std::runtime_error&) {
        refused = true;
    }
    LAPILLI_CHECK(refused);
    LAPILLI_CHECK_EQ(be::clean_subdomain(std::string(" Alpha-Web. ")).value_or(""), std::string("alpha-web"));
    LAPILLI_CHECK(!be::clean_subdomain(std::string(" ")).has_value());
    LAPILLI_CHECK_EQ(be::clean_frontend_url(std::string("Example.com/a/#x")).value_or(""), std::string("https://example.com/a"));
    for (const char* bad : {"a b", "https://x", "-a", "."}) {
        bool threw = false;
        try {
            (void)be::clean_subdomain(std::string(bad));
        } catch (const std::runtime_error&) {
            threw = true;
        }
        LAPILLI_CHECK(threw);
    }
}

LAPILLI_TEST("discovery: repositories the catalog does not cover, and folders it names that are gone") {
    test::TempDir ars;
    for (const char* name : {"Beta/.git", "alpha/.git", "Covered/.git", "plain", ".hidden/.git", "Excubitor/.git"}) std::filesystem::create_directories(ars.file(name));
    ars.write("alpha/package.json", R"({"scripts":{"dev:server":"node ."}})");
    ars.write("Beta/docker-compose.yml", "services: {}\n");
    const Json found = be::discover_services(Json{{"services", Json::array({Json{{"code", "c"}, {"cwd", ars.file("covered")}}, Json{{"code", "g"}, {"compose_file", ars.file("gone/docker-compose.yml")}}})}}, ars.str());
    std::string names;
    for (const Json& item : found["candidates"]) names += item["name"].get<std::string>() + ":" + item["suggestedRuntime"].get<std::string>() + " ";
    LAPILLI_CHECK_EQ(names, std::string("alpha:node Beta:docker-compose "));
    LAPILLI_CHECK_EQ(found["missing"].back()["code"], Json("g"));
}

LAPILLI_TEST("background job: one at a time, stop() ends it") {
    BackgroundJob job;
    std::atomic<int> runs{0};
    const auto wait_for_cancel = [&runs](const std::atomic<bool>& cancel) {
        ++runs;
        while (!cancel) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    LAPILLI_CHECK(job.start(wait_for_cancel));
    LAPILLI_CHECK(!job.start(wait_for_cancel));
    job.stop();
    LAPILLI_CHECK_EQ(runs.load(), 1);
    LAPILLI_CHECK(!job.start(wait_for_cancel));
}
