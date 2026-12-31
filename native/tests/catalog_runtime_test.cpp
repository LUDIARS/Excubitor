// Domain: local-control
// Stage 3d-2a: the supervisor's catalog at boot. The tables the supervisor owns, syncCatalog,
// SupervisorCatalogRuntime (refresh and initialize), launch/order.ts, corpus-prefs.ts,
// autostart-prefs.ts, the readiness part of preflight.ts, startSelection and runAutostart.
#include "lapilli/test/check.hpp"

#include "db/excubitor_schema.hpp"
#include "supervisor/catalog_runtime.hpp"
#include "supervisor/launch.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace sv = excubitor::supervisor;
namespace db = excubitor::db;
using lapilli::Json;

namespace {

Json svc(const std::string& code, const std::string& extra = "{}") {
    Json base = {{"code", code}, {"name", code + "-name"}, {"runtime", "node"}, {"cwd", "/srv/" + code}, {"disabled", false}};
    const Json changes = lapilli::json::parse(extra);
    for (const auto& item : changes.items()) base[item.key()] = item.value();
    return base;
}

Json catalog_of(std::vector<Json> services) {
    Json out = Json::object();
    out["services"] = Json::array();
    for (auto& service : services) out["services"].push_back(std::move(service));
    return out;
}

std::string joined(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) out += (out.empty() ? "" : ",") + item;
    return out;
}

std::vector<std::string> codes_of(const std::vector<sv::OrderedTier>& tiers) {
    std::vector<std::string> out;
    for (const auto& tier : tiers) {
        std::string group = std::to_string(tier.tier) + ":";
        for (const auto& service : tier.services) group += service["code"].get<std::string>() + "+";
        out.push_back(group);
    }
    return out;
}

sv::PreflightDeps ready_preflight() {
    sv::PreflightDeps deps;
    deps.exists = [](const std::string&) { return true; };
    deps.inject_env = [](const Json&) { return excubitor::process::EnvList{}; };
    return deps;
}

} // namespace

LAPILLI_TEST("schema: the supervisor's tables are created once and the later columns are added") {
    db::Database database(":memory:", true);
    database.exec("CREATE TABLE service_prefs (code TEXT PRIMARY KEY, uses_corpus INTEGER, updated_at INTEGER NOT NULL DEFAULT (unixepoch() * 1000))");
    db::ensure_excubitor_schema(database);
    db::ensure_excubitor_schema(database);
    const auto profile = database.all("SELECT id, configured, auto_launch, selection FROM launch_profile");
    LAPILLI_CHECK_EQ(profile.size(), std::size_t{1});
    LAPILLI_CHECK(db::as_text(profile[0][3]) == std::string("[]"));
    database.run("INSERT INTO service_prefs (code, autostart) VALUES ('alpha', 1)");
    LAPILLI_CHECK_EQ(database.all("SELECT autostart FROM service_prefs").size(), std::size_t{1});
    LAPILLI_CHECK_EQ(database.all("SELECT disk_version, reported_version FROM service_instances").size(), std::size_t{0});
    LAPILLI_CHECK_EQ(database.all("SELECT issue_dispatch_attempts FROM error_tasks").size(), std::size_t{0});
}

LAPILLI_TEST("sync: upsert keeps the id, stores JSON.stringify and soft-deletes dropped services") {
    db::Database database(":memory:", true);
    db::ensure_excubitor_schema(database);
    int next = 0;
    const auto new_id = [&next] { return "id-" + std::to_string(++next); };
    auto first = sv::sync_catalog(database, catalog_of({svc("alpha"), svc("beta")}), new_id);
    LAPILLI_CHECK_EQ(first.upserted, 2);
    LAPILLI_CHECK_EQ(first.deactivated, 0);
    auto second = sv::sync_catalog(database, catalog_of({svc("alpha", R"({"name":"Renamed"})")}), new_id);
    LAPILLI_CHECK_EQ(second.upserted, 1);
    LAPILLI_CHECK_EQ(second.deactivated, 1);
    const auto rows = database.all("SELECT id, code, name, catalog_snapshot, is_active FROM services ORDER BY code");
    LAPILLI_CHECK_EQ(rows.size(), std::size_t{2});
    LAPILLI_CHECK(db::as_text(rows[0][0]) == std::string("id-1"));
    LAPILLI_CHECK(db::as_text(rows[0][2]) == std::string("Renamed"));
    LAPILLI_CHECK(db::as_text(rows[0][3]) == lapilli::json::stringify(svc("alpha", R"({"name":"Renamed"})")));
    LAPILLI_CHECK(db::as_integer(rows[0][4]) == 1);
    LAPILLI_CHECK(db::as_integer(rows[1][4]) == 0);
    // A row a past bug left without an id goes; instances of real rows stay.
    database.exec("PRAGMA foreign_keys = OFF");
    database.run("INSERT INTO services (id, code, name, catalog_snapshot) VALUES (NULL, 'ghost', 'g', '{}')");
    database.run("INSERT INTO service_instances (id, service_id) VALUES ('i1', 'missing')");
    database.run("INSERT INTO service_instances (id, service_id) VALUES ('i2', 'id-1')");
    sv::sync_catalog(database, catalog_of({svc("alpha")}), new_id);
    LAPILLI_CHECK_EQ(database.all("SELECT 1 FROM services WHERE code = 'ghost'").size(), std::size_t{0});
    LAPILLI_CHECK_EQ(database.all("SELECT 1 FROM service_instances").size(), std::size_t{2});
}

LAPILLI_TEST("sync: an unchanged service is not written again; a changed or deactivated one is") {
    db::Database database(":memory:", true);
    db::ensure_excubitor_schema(database);
    int next = 0;
    const auto new_id = [&next] { return "id-" + std::to_string(++next); };
    sv::sync_catalog(database, catalog_of({svc("alpha"), svc("beta"), svc("gamma")}), new_id);
    database.run("UPDATE services SET updated_at = 0");
    database.run("UPDATE services SET is_active = 0 WHERE code = 'gamma'");
    const auto again = sv::sync_catalog(database, catalog_of({svc("alpha"), svc("beta", R"({"port":1})"), svc("gamma")}), new_id);
    LAPILLI_CHECK_EQ(again.upserted, 3);
    const auto rows = database.all("SELECT code, updated_at, is_active FROM services ORDER BY code");
    LAPILLI_CHECK(db::as_integer(rows[0][1]) == 0);
    LAPILLI_CHECK(db::as_integer(rows[1][1]) != 0);
    LAPILLI_CHECK(db::as_integer(rows[2][1]) != 0);
    LAPILLI_CHECK(db::as_integer(rows[2][2]) == 1);
}

LAPILLI_TEST("runtime: refresh syncs and publishes; a failed load keeps the last catalog") {
    std::vector<std::string> calls;
    bool fail = false;
    Json next = catalog_of({svc("alpha"), svc("beta")});
    sv::CatalogRuntime runtime({
        [&]() -> Json {
            calls.push_back("load");
            if (fail) throw std::runtime_error("catalog broken");
            return next;
        },
        [&](const Json&) { calls.push_back("sync"); },
        [&](const Json&) { calls.push_back("publish"); },
    });
    LAPILLI_CHECK(!runtime.service("alpha"));
    runtime.refresh();
    LAPILLI_CHECK_EQ(joined(calls), std::string("load,sync,publish"));
    LAPILLI_CHECK(runtime.service("beta").has_value());
    fail = true;
    bool threw = false;
    try {
        runtime.refresh();
    } catch (const std::runtime_error& error) {
        threw = std::string(error.what()) == "catalog broken";
    }
    LAPILLI_CHECK(threw);
    LAPILLI_CHECK(runtime.service("beta").has_value());
    fail = false;
    next = catalog_of({svc("alpha")});
    runtime.refresh();
    LAPILLI_CHECK(!runtime.service("beta"));
}

LAPILLI_TEST("initialize: reconcile, then autostart and auto-launch unless safe mode, a daily update or stop") {
    const auto run = [](bool safe, bool skip, int stop_after) {
        std::vector<std::string> calls;
        sv::CatalogRuntime runtime({[] { return catalog_of({svc("alpha")}); }, {}, {}});
        sv::CatalogStartup startup;
        startup.reconcile = [&](const Json&) { calls.push_back("reconcile"); };
        startup.safe_mode = [safe] { return safe; };
        startup.autostart = [&](const Json&, const std::function<bool()>&) { calls.push_back("autostart"); };
        startup.auto_launch = [&](const Json&, const std::function<bool()>&) { calls.push_back("launch"); };
        int checks = 0;
        sv::initialize_catalog(runtime, startup, [&] { return stop_after >= 0 && ++checks > stop_after; }, skip);
        return joined(calls);
    };
    LAPILLI_CHECK_EQ(run(false, false, -1), std::string("reconcile,autostart,launch"));
    LAPILLI_CHECK_EQ(run(true, false, -1), std::string("reconcile"));
    LAPILLI_CHECK_EQ(run(false, true, -1), std::string("reconcile"));
    LAPILLI_CHECK_EQ(run(false, false, 0), std::string(""));
    LAPILLI_CHECK_EQ(run(false, false, 1), std::string("reconcile"));
    LAPILLI_CHECK_EQ(run(false, false, 2), std::string("reconcile,autostart"));
}

LAPILLI_TEST("order: tiers, dependencies and the selection order inside a tier") {
    const auto catalog = catalog_of({
        svc("leaf-a", R"({"depends_on":["pg"]})"),
        svc("pg", R"({"project_code":"infra"})"),
        svc("cernere"),
        svc("corpus"),
        svc("hub-user", R"({"uses_corpus":true})"),
        svc("leaf-b"),
        svc("redis", R"({"project_code":"infra","project_code_note":null})"),
    });
    const auto& services = catalog["services"];
    LAPILLI_CHECK_EQ(sv::start_tier(services[0]), 5);
    LAPILLI_CHECK_EQ(sv::start_tier(services[1]), 0);
    LAPILLI_CHECK_EQ(sv::start_tier(services[2]), 1);
    LAPILLI_CHECK_EQ(sv::start_tier(services[3]), 2);
    LAPILLI_CHECK_EQ(sv::start_tier(services[4]), 3);
    LAPILLI_CHECK_EQ(joined(sv::expand_with_dependencies(services, {"leaf-a", "redis"})), std::string("pg,leaf-a,redis"));
    const auto tiers = sv::order_for_start(services, {"leaf-b", "redis", "hub-user", "leaf-a", "pg", "cernere"});
    LAPILLI_CHECK_EQ(joined(codes_of(tiers)), std::string("0:redis+pg+,1:cernere+,3:hub-user+,5:leaf-b+leaf-a+"));
}

LAPILLI_TEST("corpus and autostart: the DB override wins over the catalog") {
    const auto catalog = catalog_of({svc("corpus"), svc("hub-user", R"({"uses_corpus":true,"autostart":true})"), svc("plain")});
    LAPILLI_CHECK_EQ(joined(sv::with_corpus_if_needed(catalog, {"hub-user"}, {})), std::string("corpus,hub-user"));
    LAPILLI_CHECK_EQ(joined(sv::with_corpus_if_needed(catalog, {"hub-user"}, {{"hub-user", false}})), std::string("hub-user"));
    LAPILLI_CHECK_EQ(joined(sv::with_corpus_if_needed(catalog, {"plain"}, {{"plain", true}})), std::string("corpus,plain"));
    LAPILLI_CHECK_EQ(joined(sv::with_corpus_if_needed(catalog, {"corpus", "hub-user"}, {})), std::string("corpus,hub-user"));
    LAPILLI_CHECK_EQ(joined(sv::with_corpus_if_needed(catalog_of({svc("hub-user", R"({"uses_corpus":true})")}), {"hub-user"}, {})),
                     std::string("hub-user"));
    const auto& services = catalog["services"];
    LAPILLI_CHECK(sv::effective_autostart(services[1], {}));
    LAPILLI_CHECK(!sv::effective_autostart(services[1], {{"hub-user", false}}));
    LAPILLI_CHECK(sv::effective_autostart(services[2], {{"plain", true}}));
    LAPILLI_CHECK(!sv::effective_autostart(services[2], {}));
}

LAPILLI_TEST("prefs and profile: read from service_prefs and launch_profile") {
    db::Database database(":memory:", true);
    db::ensure_excubitor_schema(database);
    database.run("INSERT INTO service_prefs (code, uses_corpus, autostart) VALUES ('a', 1, NULL), ('b', NULL, 0), ('c', 0, 1)");
    const auto autostart = sv::read_autostart_prefs(database);
    LAPILLI_CHECK_EQ(autostart.size(), std::size_t{2});
    LAPILLI_CHECK(!autostart.at("b"));
    LAPILLI_CHECK(autostart.at("c"));
    const auto corpus = sv::read_corpus_prefs(database);
    LAPILLI_CHECK(corpus.at("a"));
    LAPILLI_CHECK(!corpus.at("c"));
    auto profile = sv::read_launch_profile(database);
    LAPILLI_CHECK(!profile.configured);
    LAPILLI_CHECK(profile.auto_launch);
    LAPILLI_CHECK(profile.selection.empty());
    database.run(R"(UPDATE launch_profile SET configured = 1, auto_launch = 0, selection = '["x", 3, "y"]' WHERE id = 1)");
    profile = sv::read_launch_profile(database);
    LAPILLI_CHECK(profile.configured);
    LAPILLI_CHECK(!profile.auto_launch);
    LAPILLI_CHECK_EQ(joined(profile.selection), std::string("x,y"));
    database.run("UPDATE launch_profile SET selection = 'not json' WHERE id = 1");
    LAPILLI_CHECK(sv::read_launch_profile(database).selection.empty());
    database.run("DELETE FROM launch_profile");
    LAPILLI_CHECK(sv::read_launch_profile(database).auto_launch);
}

LAPILLI_TEST("preflight: paths, disabled, the environment and the required keys") {
    std::set<std::string> present{"/srv/alpha", "/srv/run.bat", "/srv/compose.yml"};
    sv::PreflightDeps deps;
    deps.exists = [&present](const std::string& path) { return present.count(path) > 0; };
    deps.inject_env = [](const Json& service) {
        if (service["code"] == "broken") throw std::runtime_error("Vault binding missing for broken");
        return excubitor::process::EnvList{{"PRESENT", "x"}, {"BLANK", "  "}};
    };
    LAPILLI_CHECK(!sv::preflight_failure(svc("alpha"), deps));
    LAPILLI_CHECK_EQ(sv::preflight_failure(svc("beta"), deps).value_or(""), std::string("cwd が存在しない: /srv/beta"));
    LAPILLI_CHECK_EQ(sv::preflight_failure(svc("alpha", R"({"cwd":null})"), deps).value_or(""), std::string("cwd が未設定"));
    LAPILLI_CHECK(!sv::preflight_failure(svc("alpha", R"({"cwd":null,"start_script":"/srv/run.bat"})"), deps));
    LAPILLI_CHECK_EQ(sv::preflight_failure(svc("alpha", R"({"start_script":"/srv/none.bat"})"), deps).value_or(""),
                     std::string("start_script が存在しない: /srv/none.bat"));
    LAPILLI_CHECK(!sv::preflight_failure(svc("app", R"({"runtime":"app","cwd":null})"), deps));
    LAPILLI_CHECK_EQ(sv::preflight_failure(svc("dc", R"({"runtime":"docker-compose"})"), deps).value_or(""),
                     std::string("compose_file が未設定"));
    LAPILLI_CHECK(!sv::preflight_failure(svc("dc", R"({"runtime":"docker-compose","compose_file":"/srv/compose.yml"})"), deps));
    LAPILLI_CHECK_EQ(sv::preflight_failure(svc("alpha", R"({"disabled":true})"), deps).value_or(""), std::string("disabled in catalog"));
    LAPILLI_CHECK_EQ(sv::preflight_failure(svc("broken", R"({"cwd":"/srv/alpha"})"), deps).value_or(""),
                     std::string("Vault binding missing for broken"));
    LAPILLI_CHECK_EQ(sv::preflight_failure(svc("alpha", R"({"required_env":["PRESENT","BLANK","ABSENT"]})"), deps).value_or(""),
                     std::string("missing required env: BLANK, ABSENT"));
}

LAPILLI_TEST("startSelection: tier order, skips, the gap between tiers and stop") {
    const auto catalog = catalog_of({
        svc("leaf", R"({"depends_on":["pg"]})"),
        svc("pg", R"({"project_code":"infra"})"),
        svc("off", R"({"disabled":true})"),
        svc("unready", R"({"cwd":"/missing"})"),
        svc("failing"),
    });
    std::vector<std::string> calls;
    sv::StartSelectionOptions options;
    options.actor = "supervisor-auto-launch";
    options.preflight = ready_preflight();
    options.preflight.exists = [](const std::string& path) { return path != "/missing"; };
    options.control = [&calls](const Json& service, const std::string& action, const std::string& actor) {
        const auto code = service["code"].get<std::string>();
        calls.push_back(action + ":" + code + ":" + actor);
        if (code == "failing") throw std::runtime_error("spawn failed");
        sv::ControlResult result;
        result.ok = code != "leaf";
        result.stdout_text = "started " + code;
        result.stderr_text = "exit 1";
        return result;
    };
    int sleeps = 0;
    options.sleep = [&sleeps](std::chrono::milliseconds gap) { sleeps += gap.count() == 1500 ? 1 : 100; };
    const auto results = sv::start_selection(catalog, {"leaf", "off", "unready", "failing"}, options);
    LAPILLI_CHECK_EQ(joined(calls), std::string("start:pg:supervisor-auto-launch,start:leaf:supervisor-auto-launch,start:failing:supervisor-auto-launch"));
    LAPILLI_CHECK_EQ(sleeps, 1);
    std::vector<std::string> summary;
    for (const auto& item : results) {
        summary.push_back(item.code + "=" + (item.ok ? "ok" : "ng") + (item.skipped ? "/skip" : "") + "/" + item.message);
    }
    LAPILLI_CHECK_EQ(joined(summary), std::string("pg=ok/started pg,leaf=ng/exit 1,off=ng/skip/disabled in catalog,"
                                                  "unready=ng/skip/preflight not ready,failing=ng/spawn failed"));

    calls.clear();
    sleeps = 0;
    options.should_stop = [&calls] { return !calls.empty(); };
    sv::start_selection(catalog, {"leaf"}, options);
    LAPILLI_CHECK_EQ(joined(calls), std::string("start:pg:supervisor-auto-launch"));
    LAPILLI_CHECK_EQ(sleeps, 0);
}

LAPILLI_TEST("autostart: effective autostart, skips and failures") {
    const auto catalog = catalog_of({
        svc("on", R"({"autostart":true})"),
        svc("pref-on"),
        svc("off", R"({"autostart":true})"),
        svc("disabled", R"({"autostart":true,"disabled":true})"),
        svc("compose", R"({"autostart":true,"runtime":"docker-compose"})"),
        svc("managed", R"({"autostart":true})"),
        svc("env-fail", R"({"autostart":true})"),
        svc("spawn-fail", R"({"autostart":true})"),
    });
    std::vector<std::string> spawned;
    std::vector<std::string> failures;
    sv::AutostartDeps deps;
    deps.prefs = {{"pref-on", true}, {"off", false}};
    deps.is_managed = [](const std::string& code) { return code == "managed"; };
    deps.inject_env = [](const Json& service) {
        if (service["code"] == "env-fail") throw std::runtime_error("no vault");
        return excubitor::process::EnvList{{"K", service["code"].get<std::string>()}};
    };
    deps.spawn = [&spawned](const Json& service, const excubitor::process::EnvList& env) {
        if (service["code"] == "spawn-fail") throw std::runtime_error("port busy");
        spawned.push_back(env.at(0).second);
    };
    deps.on_failure = [&failures](const std::string& code, const std::string& message) { failures.push_back(code + ":" + message); };
    const auto result = sv::run_autostart(catalog, deps);
    LAPILLI_CHECK_EQ(joined(result.started), std::string("on,pref-on"));
    LAPILLI_CHECK_EQ(joined(spawned), std::string("on,pref-on"));
    LAPILLI_CHECK_EQ(joined(result.skipped), std::string("disabled,compose,managed"));
    LAPILLI_CHECK_EQ(joined(result.failed), std::string("env-fail,spawn-fail"));
    LAPILLI_CHECK_EQ(joined(failures), std::string("env-fail:no vault,spawn-fail:port busy"));

    deps.should_stop = [&spawned] { return spawned.size() >= 3; };
    spawned.clear();
    spawned.push_back("x");
    spawned.push_back("y");
    const auto stopped = sv::run_autostart(catalog, deps);
    LAPILLI_CHECK_EQ(joined(stopped.started), std::string("on"));
}
