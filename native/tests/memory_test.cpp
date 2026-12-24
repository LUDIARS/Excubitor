// Domain: resource-monitoring
// Stage 5e: the memory and CPU watch (src/memory/*.test.ts): what a series says, the WSL sampler's breaker,
// a whole round into the database, the error tasks it opens and the two routes.
#include "backend/memory_routes.hpp"
#include "db/excubitor_schema.hpp"
#include "memory/memory_monitor.hpp"
#include "support/test_support.hpp"

#include <lapilli/test/check.hpp>

using namespace excubitor;
using lapilli::Json;
namespace be = excubitor::backend;

namespace {

constexpr double kMiB = 1024 * 1024;
constexpr long long kNow = 1767312010000;
constexpr double kMinute = 60000;

/** `count` points a minute apart, value(i). */
std::vector<memory::Point> series(int count, const std::function<double(int)>& value) {
    std::vector<memory::Point> points;
    for (int i = 0; i < count; ++i) points.push_back({i * kMinute, value(i)});
    return points;
}

struct Fixture {
    test::TempDir dir;
    be::CatalogState catalog;
    std::unique_ptr<db::SharedDatabase> database;
    long long now = kNow;
    int ids = 0;
    std::vector<monitor::ProcEntry> processes;
    long long sampled_at = kNow;
    std::optional<std::map<std::string, monitor::DockerStat>> docker;
    std::optional<Json> metrics;
    std::vector<Json> pushed;
    std::vector<std::string> logs;
    std::unique_ptr<memory::MemoryMonitor> monitor;

    explicit Fixture(const std::string& catalog_text) {
        catalog.set(lapilli::json::parse(catalog_text));
        const std::string path = dir.file("excubitor.sqlite");
        {
            db::Database create(path, true);
            db::ensure_excubitor_schema(create);
            create.run("INSERT INTO hosts (id, hostname, name) VALUES ('h', 'pc', 'pc')");
        }
        database = std::make_unique<db::SharedDatabase>(path);
        memory::MemoryMonitorOptions options;
        options.db_path = path;
        options.default_disks = {dir.str()};
        options.catalog = [this] { return catalog.get(); };
        options.processes = [this] { return std::make_shared<const monitor::ProcessSnapshot>(monitor::ProcessSnapshot{sampled_at, processes}); };
        options.docker_stats = [this] { return docker; };
        options.metrics = [this](const std::string&) { return metrics; };
        options.now_ms = [this] { return now; };
        options.new_id = [this] { return "task-" + std::to_string(++ids); };
        options.push = [this](const Json& document) { pushed.push_back(document); };
        options.log = [this](const std::string&, int, const std::string& message, const Json& fields) { logs.push_back(message + lapilli::json::stringify(fields)); };
        monitor = std::make_unique<memory::MemoryMonitor>(std::move(options));
    }

    void running(const std::string& code, std::optional<long long> pid, long long started_at = 1) {
        database->with([&](db::Database& db) {
            db.run("INSERT INTO services (id, code, name, catalog_snapshot) VALUES (?1, ?1, ?1, '{}')", {code});
            db.run("INSERT INTO service_instances (id, service_id, host_id, state, pid, started_at) VALUES (?1, ?2, 'h', 'running', ?3, ?4)",
                   {"i-" + code, code, pid ? db::Value{static_cast<std::int64_t>(*pid)} : db::Value{}, static_cast<std::int64_t>(started_at)});
        });
    }
    std::string value(const std::string& sql) {
        return database->with([&sql](db::Database& db) { return lapilli::json::stringify(db.objects(sql)); });
    }
    Json ask(const std::string& target, int status = 200) {
        be::ApiRouterOptions options;
        options.log = [](int, const std::string&, const Json&) {};
        options.new_id = [] { return std::string("id"); };
        options.now_ms = [] { return 0LL; };
        be::ApiRouter router(options);
        be::add_memory_routes(router, catalog, *database, [this] { return now; });
        be::LocalRequest request;
        request.method = "GET";
        request.target = target;
        const auto mark = target.find('?');
        request.path = target.substr(0, mark);
        request.query = mark == std::string::npos ? "" : target.substr(mark + 1);
        request.headers = {{"Host", "127.0.0.1:17332"}};
        const auto response = router.handle(request);
        LAPILLI_CHECK(response.has_value());
        LAPILLI_CHECK_EQ(response->status, status);
        return lapilli::json::parse(response->body);
    }
};

} // namespace

LAPILLI_TEST("memory that keeps growing is a leak, a sawtooth is not") {
    const memory::LeakOptions options{60 * kMinute, 50 * kMiB};
    const auto growing = memory::detect_leak(series(41, [](int i) { return (200 + 5.0 * i) * kMiB; }), options);
    LAPILLI_CHECK_EQ(growing.verdict, "leaking");
    LAPILLI_CHECK_EQ(growing.samples, 41);
    LAPILLI_CHECK(std::abs(growing.slope_bytes_per_hour - 300 * kMiB) < 1);
    LAPILLI_CHECK_EQ(memory::detect_leak(series(41, [](int i) { return (200 + 50.0 * (i % 3)) * kMiB; }), options).verdict, "ok");
    LAPILLI_CHECK_EQ(memory::detect_leak(series(41, [](int i) { return (2000 + 1.0 * i) * kMiB; }), options).verdict, "suspect");
    LAPILLI_CHECK_EQ(memory::detect_leak(series(7, [](int i) { return i * kMiB; }), options).verdict, "insufficient");
    const auto brief = memory::detect_leak(series(20, [](int i) { return i * kMiB; }), options);
    LAPILLI_CHECK_EQ(brief.verdict, "insufficient");
    LAPILLI_CHECK_EQ(brief.latest_bytes.value_or(0), 19 * kMiB);
}

LAPILLI_TEST("a busy CPU counts when it lasts") {
    const memory::BusyOptions options{15 * kMinute, 85, 0.8, 8};
    LAPILLI_CHECK_EQ(memory::detect_sustained(series(16, [](int i) { return i % 8 == 0 ? 10.0 : 95.0; }), options).verdict, "high");
    LAPILLI_CHECK_EQ(memory::detect_sustained(series(16, [](int i) { return i == 5 ? 100.0 : 10.0; }), options).verdict, "ok");
    LAPILLI_CHECK_EQ(memory::detect_sustained(series(5, [](int) { return 100.0; }), options).verdict, "insufficient");
    LAPILLI_CHECK_EQ(memory::cpu_pct_from({1000, 0, 5}, {5000, 10000, 5}, 4).value_or(-1), 10.0);
    LAPILLI_CHECK(!memory::cpu_pct_from({1000, 0, 5}, {5000, 10000, 6}, 4));
    LAPILLI_CHECK(!memory::cpu_pct_from({1000, 0, 5}, {500, 10000, 5}, 4));
    LAPILLI_CHECK(!memory::cpu_pct_from({1000, 10000, 5}, {1000, 10000, 5}, 4));
}

LAPILLI_TEST("the alerts of this machine") {
    const double gib = 1024 * kMiB;
    const auto alerts = memory::evaluate_resource_alerts({{"/a", 3 * gib, 100 * gib}, {"/b", 8 * gib, 100 * gib}, {"/c", 50 * gib, 100 * gib}, {"/none", 0, 0}},
                                                         series(10, [](int) { return 98.0; }), series(16, [](int) { return 90.0; }), {});
    LAPILLI_CHECK_EQ(alerts.size(), std::size_t{4});
    LAPILLI_CHECK_EQ(alerts[0].message, "ストレージ残り 3% (3 GiB / 100 GiB) /a");
    LAPILLI_CHECK_EQ(alerts[0].level + alerts[1].level + alerts[2].level + alerts[3].level, "criticalwarncriticalwarn");
    LAPILLI_CHECK_EQ(alerts[2].message, "メモリ使用率 平均 98% / 最大 98% (10 分間)");
    LAPILLI_CHECK_EQ(alerts[3].message, "CPU 使用率 平均 90% / 最大 90% (15 分間の 100% が 85% 以上)");
}

LAPILLI_TEST("this machine can be read") {
    const auto memory = memory::machine_memory();
    LAPILLI_CHECK(memory.total_bytes > 0);
    LAPILLI_CHECK(memory.free_bytes > 0 && memory.free_bytes <= memory.total_bytes);
    LAPILLI_CHECK(memory::cpu_count() >= 1);
    LAPILLI_CHECK(memory::cpu_times().has_value());
    LAPILLI_CHECK_EQ(memory::cpu_busy_pct({100, 200}, {150, 300}).value_or(-1), 50.0);
    LAPILLI_CHECK(!memory::cpu_busy_pct({100, 200}, {100, 200}));
    test::TempDir dir;
    LAPILLI_CHECK_EQ(memory::disk_usage({dir.str(), dir.str(), " ", dir.file("gone/away")}).size(), std::size_t{1});
}

LAPILLI_TEST("WSL is asked, and left alone when it does not answer") {
    constexpr char kListed[] = "* U\0buntu\r\n\0docker-desktop-data\nDebian\n\nrancher-desktop\n";
    LAPILLI_CHECK_EQ(memory::parse_distro_list(std::string(kListed, sizeof(kListed) - 1)).size(), std::size_t{2});
    LAPILLI_CHECK_EQ(memory::parse_proc_stat("cpu  10 0 10 70 10 0\ncpu0 1 1 1 1\n").value_or(std::pair{0.0, 0.0}).first, 20.0);
    LAPILLI_CHECK(!memory::parse_meminfo("MemTotal: 5 kB\n"));
    long long now = kNow;
    int calls = 0;
    bool answers = true;
    double busy = 0;
    memory::WslSampler sampler({[&](const std::vector<std::string>& args) -> std::optional<std::string> {
                                    ++calls;
                                    if (!answers) return std::nullopt;
                                    if (args[0] == "-l") return "Ubuntu\n";
                                    if (args.back() == "/proc/meminfo") return "MemTotal: 1000 kB\nMemFree: 1 kB\nMemAvailable:   400 kB\n";
                                    busy += 50;
                                    return "cpu " + std::to_string(busy) + " 0 0 " + std::to_string(busy) + " 0\n";
                                },
                                [&now] { return now; }, [](int, const std::string&, const Json&) {}});
    const std::vector<monitor::ProcEntry> processes{{1, 0, 7000, "vmmemWSL", {}, {}, {}}, {2, 0, 5, "node.exe", {}, {}, {}}};
    auto samples = sampler.sample({}, &processes);
    LAPILLI_CHECK_EQ(samples.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(samples[0].rss_bytes, 600.0 * 1024);
    LAPILLI_CHECK(!samples[0].cpu_pct);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(samples[1].detail), R"({"procs":["vmmemWSL"],"side":"host"})");
    LAPILLI_CHECK_EQ(sampler.sample({}, nullptr)[0].cpu_pct.value_or(-1), 50.0);
    LAPILLI_CHECK_EQ(calls, 5);  // the list is kept for a while
    answers = false;
    for (int i = 0; i < 3; ++i) LAPILLI_CHECK(sampler.sample({}, nullptr).empty());
    LAPILLI_CHECK_EQ(calls, 8);
    LAPILLI_CHECK_EQ(sampler.sample({}, &processes).size(), std::size_t{1});
    LAPILLI_CHECK_EQ(calls, 8);
    now += 600000;
    answers = true;
    samples = sampler.sample({"Ubuntu"}, nullptr);
    LAPILLI_CHECK(!samples.at(0).cpu_pct);
}

LAPILLI_TEST("one round samples every running service and this machine") {
    Fixture f(R"({"services":[
        {"code":"web","name":"Web","runtime":"node","memory":{"enabled":true,"metrics_url":"http://x/metrics","rss_budget_mb":0.001}},
        {"code":"box","name":"Box","runtime":"docker","container_names":["box-1","gone"]},
        {"code":"quiet","name":"Quiet","runtime":"node","memory":{"enabled":false}},
        {"code":"off","name":"Off","runtime":"node"}]})");
    f.running("web", 10);
    f.running("box", std::nullopt);
    f.running("quiet", 20);
    f.processes = {{10, 1, 1000, "node", {}, {}, 100}, {11, 10, 500, "node", {}, {}, 50}, {12, 1, 9, "x", {}, {}, {}}};
    f.docker = std::map<std::string, monitor::DockerStat>{{"box-1", {"box-1", "c", 2048, 4096, 50, 1.5}}};
    f.metrics = lapilli::json::parse(R"({"memory":{"heapUsed":7,"heapTotal":9,"rss":"no"}})");
    f.monitor->run_round();
    // Named first: MSVC cannot turn a raw string with a backslash into the text of a failed check.
    const std::string samples =
        R"json([{"target_key":"web","service_instance_id":"i-web","source":"process","rss_bytes":1500,"heap_used_bytes":null,"cpu_pct":null,"pid":10,"detail":"{\"procCount\":2}"},)json"
        R"json({"target_key":"web","service_instance_id":"i-web","source":"metrics","rss_bytes":null,"heap_used_bytes":7,"cpu_pct":null,"pid":null,"detail":null},)json"
        R"json({"target_key":"box","service_instance_id":"i-box","source":"docker","rss_bytes":2048,"heap_used_bytes":null,"cpu_pct":1.5,"pid":null,"detail":"{\"container\":\"box-1\",\"limitBytes\":4096,\"percent\":50}"}])json";
    LAPILLI_CHECK_EQ(f.value("SELECT target_key, service_instance_id, source, rss_bytes, heap_used_bytes, cpu_pct, pid, detail FROM memory_samples WHERE target_kind = 'service' ORDER BY id"), samples);
    LAPILLI_CHECK_EQ(f.value("SELECT COUNT(*) AS n FROM memory_samples WHERE target_kind = 'host' AND rss_bytes > 0"), R"([{"n":1}])");
    LAPILLI_CHECK_EQ(f.pushed.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(f.pushed[0]["evaluated_at"].get<long long>(), kNow);
    LAPILLI_CHECK(f.logs.empty());

    // The same process list again gives no CPU value; a newer one does.
    f.now += 60000;
    f.monitor->run_round();
    f.now += 60000;
    f.sampled_at += 60000;
    f.processes[0].cpu_ms = 100 + 60000.0 * memory::cpu_count() / 4;
    f.monitor->run_round();
    LAPILLI_CHECK_EQ(f.value("SELECT cpu_pct FROM memory_samples WHERE source = 'process' ORDER BY id"), R"([{"cpu_pct":null},{"cpu_pct":null},{"cpu_pct":25}])");

    const Json summary = f.ask("/api/v1/memory/summary");
    LAPILLI_CHECK_EQ(summary["services"].size(), std::size_t{2});
    const Json& web = summary["services"][1];
    LAPILLI_CHECK_EQ(web["name"].get<std::string>(), "Web");
    LAPILLI_CHECK_EQ(web["heap_used_bytes"].get<int>(), 7);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(web["budget"]), R"({"rss_budget_bytes":1048.576,"cpu_budget_pct":80,"rss_ok":false,"cpu_ok":true,"ok":false})");
    LAPILLI_CHECK_EQ(web["spark"].size(), std::size_t{3});
    LAPILLI_CHECK_EQ(web["cpu_spark"].size(), std::size_t{1});
    LAPILLI_CHECK_EQ(summary["host"]["name"].get<std::string>(), "マシン全体");
    LAPILLI_CHECK_EQ(summary["host"]["leak"]["samples"].get<int>(), 0);
    const Json rows = f.ask("/api/v1/memory/series?key=web&source=process&window_min=0.5");
    LAPILLI_CHECK_EQ(rows["window_min"].get<int>(), 1);
    LAPILLI_CHECK_EQ(rows["series"].size(), std::size_t{2});
    LAPILLI_CHECK_EQ(f.ask("/api/v1/memory/series?key=", 400)["error"].get<std::string>(), "key_required");
}

LAPILLI_TEST("a leak and a busy CPU open one error task each") {
    Fixture f(R"({"services":[{"code":"web","name":"Web","runtime":"node"}],"memory_monitor":{"retention_hours":1}})");
    f.running("web", std::nullopt, kNow - 50 * 60000);
    f.database->with([](db::Database& db) {
        for (int i = 0; i <= 45; ++i) {
            db.run("INSERT INTO memory_samples (target_kind, target_key, service_instance_id, source, sampled_at, rss_bytes, cpu_pct) VALUES ('service', 'web', 'i-web', 'process', ?1, ?2, 97)",
                   {std::int64_t{kNow - (45 - i) * 60000}, std::int64_t{(100 + 10 * i) * 1048576}});
        }
        db.run("INSERT INTO memory_samples (target_kind, target_key, source, sampled_at) VALUES ('wsl', 'old', 'wsl', ?1)", {std::int64_t{kNow - 7200000}});
    });
    f.monitor->run_round();
    f.monitor->run_round();
    LAPILLI_CHECK_EQ(f.value("SELECT summary, severity, occurrence_count, service_instance_id FROM error_tasks ORDER BY summary DESC"),
                     R"json([{"summary":"[memory-leak] web RSS +600.0MB/h (100→550MiB) over 45min, 100% monotonic","severity":"warn","occurrence_count":2,"service_instance_id":"i-web"},)json"
                     R"json({"summary":"[cpu-high] web CPU 97%平均 / 97%最大 (≥85% が 100% 継続, 15min/16サンプル)","severity":"warn","occurrence_count":2,"service_instance_id":"i-web"}])json");
    LAPILLI_CHECK_EQ(f.value("SELECT COUNT(*) AS n FROM memory_samples WHERE target_kind = 'wsl'"), R"([{"n":0}])");
    LAPILLI_CHECK_EQ(f.ask("/api/v1/memory/summary")["services"][0]["leak"]["verdict"].get<std::string>(), "leaking");
}

LAPILLI_TEST("an alert keeps the time it began") {
    Fixture f(R"({"services":[],"memory_monitor":{"resource_alert":{"disk_free_warn_pct":100,"disk_free_critical_pct":100}}})");
    f.monitor->run_round();
    f.now += 60000;
    f.monitor->run_round();
    const Json alerts = f.monitor->resource_alerts();
    LAPILLI_CHECK_EQ(alerts["alerts"][0]["kind"].get<std::string>(), "disk");
    LAPILLI_CHECK_EQ(alerts["alerts"][0]["since"].get<long long>(), kNow);
    LAPILLI_CHECK_EQ(alerts["evaluated_at"].get<long long>(), kNow + 60000);
}
