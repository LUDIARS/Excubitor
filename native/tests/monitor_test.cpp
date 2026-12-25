// Domain: scanner
// Stage 5b: the monitor's parts against the values the Node version gives for the same input
// (src/scanner/*.test.ts, src/docker/*.test.ts, src/memory/process-sampler.test.ts), plus the additions of
// spec/plan/duet-ops-requirements.md.
#include "backend/service_routes.hpp"
#include "db/excubitor_schema.hpp"
#include "monitor/docker_engine.hpp"
#include "monitor/downtime.hpp"
#include "monitor/health_probe.hpp"
#include "monitor/health_state.hpp"
#include "monitor/inventory.hpp"
#include "monitor/monitor.hpp"
#include "monitor/periodic.hpp"
#include "monitor/port_report.hpp"
#include "monitor/process_snapshot.hpp"
#include "monitor/process_table.hpp"
#include "support/test_support.hpp"

#include <lapilli/http/server.hpp>
#include <lapilli/test/check.hpp>

#include <atomic>
#include <thread>

using namespace excubitor;
using namespace excubitor::monitor;
using lapilli::Json;

namespace {

Json service(const std::string& code, Json more = Json::object()) {
    Json out{{"code", code}, {"name", "Name " + code}, {"runtime", "node"}};
    out.update(more);
    return out;
}

/** A database with the schema and one row per service. */
struct Store {
    test::TempDir dir;
    std::unique_ptr<db::SharedDatabase> database;
    explicit Store(const std::vector<std::string>& codes) {
        const std::string path = dir.file("excubitor.sqlite");
        {
            db::Database create(path, true);
            db::ensure_excubitor_schema(create);
            for (const std::string& code : codes) {
                create.run("INSERT INTO services (id, code, name, catalog_snapshot) VALUES (?1, ?1, ?1, '{}')", {code});
            }
        }
        database = std::make_unique<db::SharedDatabase>(path);
    }
    std::string text(const std::string& sql) {
        const auto rows = database->with([&](db::Database& db) { return db.all(sql); });
        if (rows.empty()) return "(none)";
        std::string out;
        for (const auto& value : rows[0]) {
            if (!out.empty()) out += "|";
            if (const auto text = db::as_text(value)) out += *text;
            else if (const auto number = db::as_integer(value)) out += std::to_string(*number);
            else out += "null";
        }
        return out;
    }
};

ServiceHealth up() { return {true, "http", "HTTP 200", std::nullopt}; }
ServiceHealth down(const std::string& detail = "HTTP 503") { return {false, "failed", detail, std::nullopt}; }

struct Discord {
    std::vector<std::string> sent;
    bool broken = false;
    daily::DiscordConfig config{.webhook_url = "https://discord.com/api/webhooks/123/token"};
    AlertDeps deps() {
        return {[this] { return std::optional(config); },
                [this](const std::string&, const std::string& content) {
                    if (broken) throw std::runtime_error("network down");
                    sent.push_back(content);
                },
                [](int, const std::string&, const Json&) {}};
    }
};

} // namespace

LAPILLI_TEST("process table: ps output and CPU times") {
    LAPILLI_CHECK_EQ(parse_posix_cpu_time("01:02").value_or(-1), 62000.0);
    LAPILLI_CHECK_EQ(parse_posix_cpu_time("1-02:03:04").value_or(-1), ((24 + 2) * 3600 + 3 * 60 + 4) * 1000.0);
    LAPILLI_CHECK(!parse_posix_cpu_time("x:1"));
    const auto rows = parse_posix_proc_list(
        "    1     0  2048 00:00:03     100 systemd  /sbin/init splash\n"
        "junk\n"
        "   20     1    10 00:00:00       5 worker\n", 1000000);
    LAPILLI_CHECK_EQ(rows.size(), 2u);
    LAPILLI_CHECK_EQ(rows[0].rss, 2048.0 * 1024);
    LAPILLI_CHECK_EQ(rows[0].cpu_ms.value_or(-1), 3000.0);
    LAPILLI_CHECK_EQ(rows[0].started_at.value_or(-1), 900000.0);
    LAPILLI_CHECK_EQ(rows[0].command_line.value_or(""), "/sbin/init splash");
    LAPILLI_CHECK_EQ(rows[1].command_line.value_or(""), "worker");
}

LAPILLI_TEST("process table: a tree is summed once, cycles included") {
    std::vector<ProcEntry> rows(4);
    rows[0] = {10, 1, 100, {}, {}, {}, 5.0};
    rows[1] = {11, 10, 200, {}, {}, {}, 7.0};
    rows[2] = {12, 11, 300, {}, {}, {}, std::nullopt};
    rows[3] = {10, 12, 100, {}, {}, {}, 5.0};
    const auto usage = sum_tree(rows, 10);
    LAPILLI_CHECK_EQ(usage.rss_bytes, 600.0);
    LAPILLI_CHECK_EQ(usage.process_count, 3);
    LAPILLI_CHECK_EQ(usage.cpu_ms.value_or(-1), 12.0);
    LAPILLI_CHECK_EQ(sum_tree(rows, 99).process_count, 0);
}

LAPILLI_TEST("process table: this machine lists this process") {
    const auto rows = list_processes();
    LAPILLI_CHECK(rows.has_value() && !rows->empty());
    bool named = false;
    for (const auto& row : *rows) named = named || (row.command_line && row.command_line->find("monitor") != std::string::npos && row.started_at);
    LAPILLI_CHECK(named);
}

LAPILLI_TEST("process snapshot: the shape of the route, and too old means none") {
    long long now = 1000;
    ProcessSnapshotStore store([&now] { return now; });
    LAPILLI_CHECK(store.fresh() == nullptr);
    store.publish({ProcEntry{10, 1, 2048, "node.exe", 1234.0, "node lictor.mjs", 15.0}, ProcEntry{11, 1, 5, {}, {}, {}, {}}});
    LAPILLI_CHECK_EQ(lapilli::json::stringify(process_snapshot_json(*store.fresh())),
                     R"({"sampled_at":1000,"processes":[{"pid":10,"ppid":1,"rss":2048,"cpu_ms":15,"name":"node.exe","started_at":1234,"command_line":"node lictor.mjs"},{"pid":11,"ppid":1,"rss":5,"cpu_ms":null,"name":"","started_at":null,"command_line":""}]})");
    LAPILLI_CHECK_EQ(lapilli::json::stringify(process_snapshot_push_json(*store.fresh())["processes"][1]), R"({"pid":11,"ppid":1,"rss":5})");
    now += kProcessSnapshotMaxAgeMs + 1;
    LAPILLI_CHECK(store.fresh() == nullptr);
}

LAPILLI_TEST("docker: endpoints") {
    LAPILLI_CHECK_EQ(parse_engine_host("tcp://127.0.0.1:2375", true)->describe(), "tcp://127.0.0.1:2375");
    LAPILLI_CHECK_EQ(parse_engine_host("tcp://[::1]:2376/", false)->host, "::1");
    LAPILLI_CHECK_EQ(parse_engine_host("tcp://docker", false)->port, 2375);
    LAPILLI_CHECK_EQ(parse_engine_host("npipe:////./pipe/docker_engine", true)->socket_path, "\\\\.\\pipe\\docker_engine");
    LAPILLI_CHECK_EQ(parse_engine_host("unix:///run/d.sock", false)->socket_path, "/run/d.sock");
    LAPILLI_CHECK_EQ(parse_engine_host("  ", true)->socket_path, "\\\\.\\pipe\\docker_engine");
    LAPILLI_CHECK(!parse_engine_host("http://x", false));
    LAPILLI_CHECK(!parse_engine_host("tcp://x:99999", false));

    test::FakeEnv env({{"DOCKER_HOST", "tcp://env:1"}});
    LAPILLI_CHECK_EQ(resolve_engine_endpoint(Json{{"docker", {{"host", "tcp://cfg:2"}}}}, env, false).endpoint.describe(), "tcp://cfg:2");
    const auto wrong = resolve_engine_endpoint(Json{{"docker", {{"host", "nope"}}}}, env, false);
    LAPILLI_CHECK_EQ(wrong.endpoint.describe(), "tcp://env:1");
    LAPILLI_CHECK_EQ(wrong.invalid.value_or(""), "nope");
    LAPILLI_CHECK_EQ(resolve_engine_endpoint(Json::object(), env, false).endpoint.describe(), "tcp://env:1");
}

LAPILLI_TEST("docker: container rows and stats") {
    const auto row = to_docker_container(lapilli::json::parse(
        R"({"Id":"abc","Names":["/pg"," /x"],"Image":"postgres:17","State":"Running","Status":"Up 2 hours","Ports":[{"IP":"0.0.0.0","PrivatePort":5432,"PublicPort":5433,"Type":"tcp"},{"PrivatePort":80,"Type":"tcp"}]})"));
    LAPILLI_CHECK_EQ(row.names.size(), 2u);
    LAPILLI_CHECK_EQ(row.names[0], "pg");
    LAPILLI_CHECK_EQ(row.state, "running");
    LAPILLI_CHECK_EQ(row.ports, "0.0.0.0:5433->5432/tcp, 80/tcp");
    const auto stat = docker_stat_from_api(lapilli::json::parse(
        R"({"id":"abc","name":"/pg","memory_stats":{"usage":300,"limit":1000,"stats":{"inactive_file":100}},"cpu_stats":{"cpu_usage":{"total_usage":200},"system_cpu_usage":1000,"online_cpus":2},"precpu_stats":{"cpu_usage":{"total_usage":100},"system_cpu_usage":500}})"));
    LAPILLI_CHECK_EQ(stat.name, "pg");
    LAPILLI_CHECK_EQ(stat.used_bytes.value_or(-1), 200.0);
    LAPILLI_CHECK_EQ(stat.percent.value_or(-1), 20.0);
    LAPILLI_CHECK_EQ(stat.cpu_percent.value_or(-1), 40.0);
    LAPILLI_CHECK(!docker_stat_from_api(lapilli::json::parse(R"({"cpu_stats":{"cpu_usage":{"total_usage":2},"system_cpu_usage":5},"precpu_stats":{"cpu_usage":{"total_usage":1},"system_cpu_usage":5}})")).cpu_percent);
}

LAPILLI_TEST("docker: a service's state from its containers") {
    const Json svc = service("db", {{"container_names", {"a", "b"}}});
    DockerContainer a{"1", {"a"}, "", "running", "Up", ""};
    DockerContainer b{"2", {"b"}, "", "exited", "Exited (0)", ""};
    LAPILLI_CHECK_EQ(infer_container_state(svc, {a, b}).state, "degraded");
    LAPILLI_CHECK_EQ(infer_container_state(svc, {a}).state, "running");
    LAPILLI_CHECK_EQ(infer_container_state(svc, {b}).state, "stopped");
    const auto none = infer_container_state(svc, {});
    LAPILLI_CHECK_EQ(none.state, "stopped");
    LAPILLI_CHECK_EQ(lapilli::json::stringify(none.detail), R"({"reason":"no container matched"})");
}

LAPILLI_TEST("probes: http, tcp, port, process and nothing to check") {
    auto server = std::make_unique<lapilli::http::Server>(lapilli::http::ServerOptions{}, lapilli::http::synchronous([](const lapilli::http::ServerRequest& request) {
        lapilli::http::ServerResponse response;
        response.status = request.path == "/bad" ? 503 : 200;
        response.headers.emplace_back("content-type", request.path == "/text" ? "text/plain" : "application/json");
        response.body = R"({"ok":true,"version":" 1.2.3 "})";
        return response;
    }));
    const int port = server->listen();
    server->start();
    const std::string base = "http://127.0.0.1:" + std::to_string(port);
    const HealthObservations seen{std::set<long long>{4000, 5000}, std::set<long long>{5000}, std::set<std::string>{"hora.exe"}};
    const auto probe = [&](const Json& more) { return probe_service(service("s", more), seen); };

    const auto good = probe({{"health", {{"type", "http"}, {"url", base + "/health"}}}});
    LAPILLI_CHECK(good.ok);
    LAPILLI_CHECK_EQ(good.detail.value_or(""), "HTTP 200");
    LAPILLI_CHECK_EQ(good.reported_version.value_or(""), "1.2.3");
    const auto text = probe({{"health", {{"type", "http"}, {"url", base + "/text"}}}});
    LAPILLI_CHECK(text.ok && !text.reported_version);
    const auto bad = probe({{"health", {{"type", "http"}, {"url", base + "/bad"}}}});
    LAPILLI_CHECK(!bad.ok);
    LAPILLI_CHECK_EQ(bad.reason, "failed");
    LAPILLI_CHECK_EQ(bad.detail.value_or(""), "HTTP 503");
    LAPILLI_CHECK_EQ(probe({{"health", {{"type", "http"}}}}).detail.value_or(""), "http health url missing");

    const auto tcp = probe({{"port", port}, {"health", {{"type", "tcp"}}}});
    LAPILLI_CHECK(tcp.ok);
    LAPILLI_CHECK_EQ(tcp.reason, "tcp");
    server.reset();
    LAPILLI_CHECK(!probe({{"port", port}, {"health", {{"type", "tcp"}}}}).ok);
    LAPILLI_CHECK(!probe({{"health", {{"type", "http"}, {"url", base + "/health"}}}}).ok);

    LAPILLI_CHECK_EQ(probe({{"port", 4000}}).detail.value_or(""), "service:4000");
    LAPILLI_CHECK(!probe({{"port", 4000}, {"tailscale_serve", true}}).ok);
    LAPILLI_CHECK(probe({{"port", 5000}, {"tailscale_serve", true}}).ok);
    LAPILLI_CHECK_EQ(probe({{"port", 1}, {"frontend_port", 2}}).detail.value_or(""), "no configured port listening (1,2)");
    LAPILLI_CHECK_EQ(probe(Json::object()).reason, "not_configured");
    LAPILLI_CHECK(probe({{"process_match", "Hora.exe"}, {"health", {{"type", "process"}}}}).ok);
    LAPILLI_CHECK_EQ(probe({{"health", {{"type", "process"}}}}).reason, "not_configured");
}

LAPILLI_TEST("probes: a native service answers only from its recorded pid") {
    const Json svc = service("n", {{"runtime", "native"}, {"port", 7000}});
    process::PortListener listener;
    listener.port = 7000;
    listener.pids = {42};
    LAPILLI_CHECK(verify_native_ownership(svc, up(), {listener}, 42).ok);
    LAPILLI_CHECK(verify_native_ownership(svc, up(), {listener}, std::nullopt).ok);
    LAPILLI_CHECK(verify_native_ownership(svc, up(), {}, 7).ok);
    LAPILLI_CHECK_EQ(verify_native_ownership(svc, up(), {listener}, 7).detail.value_or(""),
                     "declared port is held by pid 42, not the recorded pid 7");
}

LAPILLI_TEST("health states: rows, history only on a change or a heartbeat") {
    Store store({"a", "b"});
    const Json services = Json::array({service("a"), service("b")});
    ServiceHealth good = up();
    good.reported_version = "1.0.0";
    LAPILLI_CHECK(write_health_states(*store.database, services, {{"a", good}, {"b", {}}}, 1000, 300000).empty());
    LAPILLI_CHECK_EQ(store.text("SELECT state, last_seen_at, reported_version FROM service_instances"), "running|1000|1.0.0");
    LAPILLI_CHECK_EQ(store.text("SELECT COUNT(*) FROM service_instances"), "1");
    LAPILLI_CHECK_EQ(store.text("SELECT ok, detail FROM liveness_history"), R"(1|{"source":"health","reason":"http","detail":"HTTP 200"})");
    (void)write_health_states(*store.database, services, {{"a", good}}, 61000, 300000);
    LAPILLI_CHECK_EQ(store.text("SELECT COUNT(*) FROM liveness_history"), "1");
    const auto changes = write_health_states(*store.database, services, {{"a", down()}}, 121000, 300000);
    LAPILLI_CHECK_EQ(changes.size(), 1u);
    LAPILLI_CHECK(!changes[0].up);
    LAPILLI_CHECK_EQ(store.text("SELECT state, last_seen_at, reported_version FROM service_instances"), "stopped|61000|null");
    (void)write_health_states(*store.database, services, {{"a", down()}}, 421000, 300000);
    LAPILLI_CHECK_EQ(store.text("SELECT COUNT(*) FROM liveness_history"), "3");
    LAPILLI_CHECK(last_seen_up(*store.database).empty());
}

LAPILLI_TEST("downtime alerts: once after the threshold, one recovery, retry after a failure") {
    Store store({"svc"});
    const Json services = Json::array({service("svc")});
    Discord discord;
    const auto at = [&](long long now, const ServiceHealth& health) {
        process_downtime_alerts(*store.database, services, {{"svc", health}}, now, discord.deps());
    };
    at(1000, down());
    at(60999, down());
    LAPILLI_CHECK_EQ(discord.sent.size(), 0u);
    discord.broken = true;
    at(61000, down());
    at(80000, down());
    LAPILLI_CHECK_EQ(store.text("SELECT notified_at, last_attempt_at, last_error FROM health_alert_state"), "null|61000|network down");
    discord.broken = false;
    at(92000, down());
    at(121000, down());
    LAPILLI_CHECK_EQ(discord.sent.size(), 1u);
    LAPILLI_CHECK_EQ(discord.sent[0], "🚨 **Service down: Name svc (svc)**\nDown for 1m 31s (since 1970-01-01T00:00:01.000Z).\nHealth: failed — HTTP 503");
    at(152000, up());
    LAPILLI_CHECK_EQ(discord.sent.size(), 2u);
    LAPILLI_CHECK_EQ(discord.sent[1], "✅ **Service recovered: Name svc (svc)**\nDowntime: 2m 31s.\nHealthy at 1970-01-01T00:02:32.000Z.");
    LAPILLI_CHECK_EQ(store.text("SELECT down_since, notified_at FROM health_alert_state"), "null|null");
}

LAPILLI_TEST("downtime alerts: many at once are one message, and always_on false is not told") {
    const std::vector<std::string> codes{"a", "b", "c", "d", "e", "f"};
    Store store(codes);
    Json services = Json::array();
    HealthResults results;
    for (const std::string& code : codes) {
        services.push_back(code == "f" ? service(code, {{"watch", {{"always_on", false}}}}) : service(code));
        results[code] = down();
    }
    Discord discord;
    process_downtime_alerts(*store.database, services, results, 1000, discord.deps());
    process_downtime_alerts(*store.database, services, results, 61000, discord.deps());
    LAPILLI_CHECK_EQ(discord.sent.size(), 1u);
    LAPILLI_CHECK(discord.sent[0].find("5 services went down in the same check") != std::string::npos);
    LAPILLI_CHECK(discord.sent[0].find("a, b, c, d, e") != std::string::npos);
    LAPILLI_CHECK_EQ(store.text("SELECT COUNT(*) FROM health_alert_state WHERE notified_at IS NOT NULL"), "5");

    LAPILLI_CHECK_EQ(mass_drop({"a", "b", "c", "d", "e"}, results).size(), 5u);
    LAPILLI_CHECK(mass_drop({"a", "b", "c", "d"}, results).empty());
    HealthResults mostly_up = results;
    std::set<std::string> many(codes.begin(), codes.end());
    for (int i = 0; i < 20; ++i) {
        many.insert("x" + std::to_string(i));
        mostly_up["x" + std::to_string(i)] = up();
    }
    LAPILLI_CHECK(mass_drop(many, mostly_up).empty());
}

LAPILLI_TEST("downtime summaries") {
    const auto summary = compute_downtime({{1000, true}, {2000, false}, {5000, false}, {7000, true}, {9000, false}}, 1000, 11000, 10000);
    LAPILLI_CHECK_EQ(summary.downtime_ms, 7000);
    LAPILLI_CHECK_EQ(summary.incidents, 2);
    LAPILLI_CHECK_EQ(summary.current_down_since.value_or(-1), 9000);
    LAPILLI_CHECK_EQ(summary.current_down_ms, 2000);
    const auto carried = compute_downtime({{500, false}, {4000, false}, {8000, true}}, 1000, 11000, 10000);
    LAPILLI_CHECK_EQ(carried.downtime_ms, 7000);
    LAPILLI_CHECK_EQ(carried.incidents, 0);
    LAPILLI_CHECK(!carried.current_down_since);
    LAPILLI_CHECK_EQ(carried.last_down_at.value_or(-1), 4000);
    const auto whole = compute_downtime({{500, false}}, 1000, 11000, 10000);
    LAPILLI_CHECK_EQ(whole.uptime_ratio.value_or(-1), 0.0);
    LAPILLI_CHECK_EQ(whole.current_down_since.value_or(-1), 500);
    LAPILLI_CHECK_EQ(whole.current_down_ms, 10500);

    Store store({"a", "b"});
    (void)write_health_states(*store.database, {service("a"), service("b")}, {{"a", down()}}, 1000, 1);
    DowntimeReader reader(*store.database, [] { return 61000LL; });
    const auto read = reader.read({"a", " a ", "b", ""}, 1);
    LAPILLI_CHECK_EQ(read.size(), 1u);
    LAPILLI_CHECK_EQ(read.at("a").downtime_ms, 60000);
}

LAPILLI_TEST("ports: declared twice, foreign holders, develop pairs") {
    const Json catalog{{"services", {service("a", {{"port", 1000}}), service("b", {{"port", 1000}}), service("c", {{"port", 2000}, {"project_code", "P"}}),
                                     service("c-dev", {{"port", 2000}, {"project_code", "P"}, {"develop_derived", true}, {"develop_from", "c"}})}}};
    const auto declared = detect_declared_conflicts(catalog);
    LAPILLI_CHECK_EQ(declared.size(), 1u);
    LAPILLI_CHECK_EQ(declared[0].codes[1], "b:service");

    process::PortListener foreign;
    foreign.port = 1000;
    foreign.pids = {9};
    foreign.process_names = {"node.exe"};
    foreign.bindings = {{"127.0.0.1", 9, "node.exe"}};
    process::PortListener shared = foreign;
    shared.port = 2000;
    const auto report = build_port_report(catalog, {{"a", "stopped"}, {"b", "running"}, {"c", "running"}, {"c-dev", "running"}}, {foreign, shared});
    LAPILLI_CHECK(report.has_conflict);
    LAPILLI_CHECK(report.services[0].conflict);
    LAPILLI_CHECK(!report.services[1].conflict);
    LAPILLI_CHECK(report.services[2].conflict && report.services[3].conflict);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(report.to_json()["listeners"][0]),
                     R"({"port":1000,"pids":[9],"processNames":["node.exe"],"bindings":[{"address":"127.0.0.1","pid":9,"processName":"node.exe"}]})");

    LAPILLI_CHECK(classify_port_ownership(1000, 9, {foreign}, true, true).owner == PortOwner::managed);
    const auto unmanaged = classify_port_ownership(1000, 8, {foreign}, true, true);
    LAPILLI_CHECK(unmanaged.owner == PortOwner::unmanaged && !unmanaged.health_trusted);
    LAPILLI_CHECK_EQ(unmanaged.reason.value_or(""), "port 1000 を管理外のプロセス (pid=9) が握っている — Excubitor が把握している pid は 8");
    LAPILLI_CHECK(!classify_port_ownership(3000, {}, {foreign}, true, true).health_trusted);
    LAPILLI_CHECK(classify_port_ownership(3000, {}, {foreign}, false, true).health_trusted);
    LAPILLI_CHECK(classify_port_ownership(1000, 8, {foreign}, true, false).owner == PortOwner::unknown);
}

LAPILLI_TEST("ports: the cache answers before the first read and then with what was read") {
    std::atomic<int> reads{0};
    const auto catalog = std::make_shared<const Json>(Json{{"services", {service("a", {{"port", 1000}})}}});
    PortReportCache cache({[catalog] { return catalog; }, [] { return StateByCode{{"a", "running"}}; },
                           [&reads] {
                               ++reads;
                               process::PortListener listener;
                               listener.port = 1000;
                               return std::vector<process::PortListener>{listener};
                           },
                           [](const std::string&) {}, std::chrono::milliseconds(60000)});
    const auto before = cache.snapshot();
    LAPILLI_CHECK(!before.listeners_observed);
    LAPILLI_CHECK_EQ(before.report->services.size(), 1u);
    cache.start();
    for (int i = 0; i < 200 && !cache.snapshot().listeners_observed; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    LAPILLI_CHECK(cache.snapshot().report->services[0].listening);
    LAPILLI_CHECK_EQ(reads.load(), 1);
    cache.stop();
}

LAPILLI_TEST("periodic: runs again after the interval, survives a failure, wakes early") {
    std::atomic<int> runs{0};
    std::atomic<int> failures{0};
    PeriodicTask task({[&runs] {
                           if (++runs == 1) throw std::runtime_error("once");
                       },
                       [&runs] { return std::chrono::milliseconds(runs.load() < 3 ? 1 : 60000); }, [&failures](const std::string&) { ++failures; }, {}});
    task.start();
    for (int i = 0; i < 300 && runs < 3; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    LAPILLI_CHECK_EQ(runs.load(), 3);
    LAPILLI_CHECK_EQ(failures.load(), 1);
    task.wake();
    for (int i = 0; i < 300 && runs < 4; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    LAPILLI_CHECK_EQ(runs.load(), 4);
    task.stop();

    std::atomic<int> now{0};
    std::atomic<int> most{0};
    std::atomic<int> done{0};
    for_each_limited(20, 3, [&](std::size_t) {
        const int running = ++now;
        int seen = most.load();
        while (running > seen && !most.compare_exchange_weak(seen, running)) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        --now;
        ++done;
    });
    LAPILLI_CHECK_EQ(done.load(), 20);
    LAPILLI_CHECK(most.load() <= 3);
}

LAPILLI_TEST("service view: ports and versions") {
    const auto view = [](const Json& snapshot, std::optional<long long> observed) {
        return lapilli::json::stringify(backend::service_port_view(snapshot, true, observed));
    };
    LAPILLI_CHECK_EQ(view({{"port", 80}}, 81), R"({"port":80,"observed_port":81,"port_source":"catalog","port_mismatch":true})");
    LAPILLI_CHECK_EQ(view(Json::object(), 81), R"({"port":81,"observed_port":81,"port_source":"observation","port_mismatch":false})");
    LAPILLI_CHECK_EQ(view(Json::object(), std::nullopt), R"({"port":null,"observed_port":null,"port_source":"none","port_mismatch":false})");
    LAPILLI_CHECK_EQ(view({{"port", 99999}}, std::nullopt), R"({"port":null,"observed_port":null,"port_source":"invalid_catalog","port_mismatch":false})");
    LAPILLI_CHECK_EQ(backend::reconcile_status("1.0", " 1.0 "), "match");
    LAPILLI_CHECK_EQ(backend::reconcile_status("1.0", "1.1"), "mismatch");
    LAPILLI_CHECK_EQ(backend::reconcile_status("0.0.0+unversioned", "0.0.0+unversioned"), "unknown");
    LAPILLI_CHECK_EQ(backend::reconcile_status(std::nullopt, "1"), "unknown");
}

LAPILLI_TEST("docker: the engine over TCP, and what a wrong answer says") {
    lapilli::http::Server server({}, lapilli::http::synchronous([](const lapilli::http::ServerRequest& request) {
        if (request.target == "/v1.41/containers/json?all=1") {
            return lapilli::http::ServerResponse::json(200, R"([{"Id":"1","Names":["/pg"],"State":"running","Status":"Up"},{"Id":"2","Names":["/old"],"State":"exited"}])");
        }
        if (request.target == "/v1.41/containers/1/stats?stream=false") {
            return lapilli::http::ServerResponse::json(200, R"({"name":"/pg","memory_stats":{"usage":10,"limit":100}})");
        }
        return lapilli::http::ServerResponse::json(500, R"({"message":"no"})");
    }));
    EngineEndpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = server.listen();
    server.start();
    LAPILLI_CHECK_EQ(list_containers(endpoint).size(), 2u);
    const auto stats = sample_docker_stats(endpoint);
    LAPILLI_CHECK(stats && stats->size() == 1u);
    LAPILLI_CHECK_EQ(stats->at("pg").percent.value_or(-1), 10.0);
    std::string error;
    try {
        (void)engine_get_json(endpoint, "/nope", std::chrono::milliseconds(2000));
    } catch (const DockerEngineError& caught) {
        error = caught.what();
    }
    LAPILLI_CHECK_EQ(error, "GET /nope → 500: {\"message\":\"no\"}");
}

LAPILLI_TEST("inventory: container states and the versions on disk") {
    Store store({"pg", "tool", "excubitor"});
    test::TempDir checkout;
    checkout.write("package.json", R"({"name":"tool","version":"3.2.1"})");
    lapilli::http::Server server({}, lapilli::http::synchronous([](const lapilli::http::ServerRequest&) {
        return lapilli::http::ServerResponse::json(200, R"([{"Id":"c1","Names":["/pg"],"State":"running","Status":"Up"}])");
    }));
    EngineEndpoint endpoint;
    endpoint.host = "127.0.0.1";
    endpoint.port = server.listen();
    server.start();
    store.database->with([](db::Database& db) {
        db.run("INSERT INTO service_instances (id, service_id, state) VALUES ('i', 'tool', 'running')");
    });
    const Json catalog{{"services", {service("pg", {{"runtime", "docker"}, {"port", 5432}, {"container_names", {"pg"}}}),
                                     service("tool", {{"cwd", checkout.str()}})}}};
    int next = 0;
    InventoryDeps deps{"", "host-1", [&] { return endpoint; }, [&next] { return "id-" + std::to_string(++next); },
                       [](const Json&) { return std::string("1.4.9"); }, [](int, const std::string&, const Json&) {}};
    run_inventory_pass(*store.database, catalog, deps);
    run_inventory_pass(*store.database, catalog, deps);
    LAPILLI_CHECK_EQ(store.text("SELECT si.state, si.docker_id, si.port, h.hostname FROM service_instances si JOIN hosts h ON h.id = si.host_id"),
                     "running|c1|5432|host-1");
    LAPILLI_CHECK_EQ(store.text("SELECT package_version, disk_version FROM service_instances WHERE id = 'i'"), "3.2.1|3.2.1");
    LAPILLI_CHECK_EQ(store.text("SELECT COUNT(*) FROM hosts"), "1");
}

LAPILLI_TEST("the service routes: gone services are marked, the newest checks are kept, command lines stay on this machine") {
    Store store({"web", "old"});
    store.database->with([](db::Database& db) {
        db.run("UPDATE services SET is_active = 0 WHERE code = 'old'");
        db.run("INSERT INTO service_instances (id, service_id, state) VALUES ('i', 'web', 'running')");
        db.run("WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 2005) "
               "INSERT INTO liveness_history (service_instance_id, ok, probed_at) SELECT 'i', 1, i FROM n");
    });
    const test::FakeEnv env;
    MonitorOptions options;
    options.db_path = store.dir.file("excubitor.sqlite");
    options.root = store.dir.str();
    options.hostname = "pc";
    options.env = &env;
    options.catalog = [] { return std::make_shared<const Json>(Json{{"services", Json::array()}}); };
    options.now_ms = [] { return 3000LL; };
    options.new_id = [] { return std::string("id"); };
    options.excubitor_disk_version = [](const Json&) { return std::string("1"); };
    options.discord = [] { return std::optional<daily::DiscordConfig>(); };
    options.push = [](const std::string&, const Json&) {};
    options.log = [](const std::string&, int, const std::string&, const Json&) {};
    Monitor monitor(options);
    const backend::CatalogState catalog;
    backend::ApiRouter router{backend::ApiRouterOptions{{{}, {"console.example.test"}, {"console.example.test"}}, [](const std::string&) { return true; }, [](int, const std::string&, const Json&) {}, [] { return std::string("id"); }, [] { return 0LL; }}};
    backend::add_service_routes(router, monitor, catalog, {"pc", [] { return 3000LL; }, 1000, [](const std::string&) { return Json(nullptr); }});
    const auto ask = [&router](const std::string& path, const std::string& host = "127.0.0.1:17332") {
        backend::LocalRequest request;
        request.method = "GET";
        request.target = request.path = path;
        request.headers = {{"Host", host}, {"cf-access-jwt-assertion", "made-up"}};
        const auto answer = router.handle(request).value();
        return std::pair(answer.status, lapilli::json::parse(answer.body));
    };
    LAPILLI_CHECK_EQ(ask("/api/v1/services").second["services"].size(), std::size_t{1});
    LAPILLI_CHECK_EQ(ask("/api/v1/services/web").second["is_active"], Json(true));
    LAPILLI_CHECK_EQ(ask("/api/v1/services/old").second["is_active"], Json(false));
    const Json series = ask("/api/v1/services/web/liveness").second["series"];
    LAPILLI_CHECK_EQ(series.size(), std::size_t{2000});
    LAPILLI_CHECK_EQ(series.front()["t"], Json(6));
    LAPILLI_CHECK_EQ(series.back()["t"], Json(2005));
    // Not refused; nothing is sampled here, as the monitor does not run.
    LAPILLI_CHECK_EQ(ask("/api/v1/processes/snapshot").first, 503);
    const auto outside = ask("/api/v1/processes/snapshot", "console.example.test");
    LAPILLI_CHECK_EQ(outside.first, 403);
    LAPILLI_CHECK_EQ(outside.second["error"], Json("local_only"));
}
