// Domain: logging
// Stage 5d: the log side of excubitor-backend (src/log/*.test.ts): the ring buffers, both tails, the error
// rules, the search over JSONL and Parquet, the daily packing and the routes. The Parquet part runs when the
// DuckDB library is there (EXCUBITOR_DUCKDB_LIBRARY, or node_modules of the checkout).
#include "backend/log_routes.hpp"
#include "common/node_path.hpp"
#include "db/excubitor_schema.hpp"
#include "log/file_range.hpp"
#include "log/log_query.hpp"
#include "log/parquet_compactor.hpp"
#include "log/vestigium.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <thread>

#ifndef EXCUBITOR_SOURCE_DIR
// CMake gives the checkout. The review reads this file without CMake.
#define EXCUBITOR_SOURCE_DIR "."
#endif

using namespace excubitor;
using lapilli::Json;
namespace be = excubitor::backend;

namespace {

/** 2026-01-02T00:00:10Z */
constexpr long long kNow = 1767312010000;
constexpr long long kDay = 86400000;

void write(const std::string& path, const std::string& text, bool append = false) {
    const auto file = lapilli::fs::from_utf8(path);
    std::filesystem::create_directories(file.parent_path());
    std::ofstream out(file, append ? std::ios::binary | std::ios::app : std::ios::binary);
    out << text;
    LAPILLI_CHECK(out.good());
}

std::string record(long long ts, const std::string& msg, const std::string& level = "info", const std::string& channel = "app") {
    return lapilli::json::stringify(Json{{"ts", ts}, {"level", level}, {"service", "alpha"}, {"channel", channel}, {"msg", msg}}) + "\n";
}

std::string texts(const std::vector<log::LogLine>& lines) {
    std::string out;
    for (const auto& line : lines) out += line.code + "/" + line.channel + ":" + line.line + ";";
    return out;
}

const auto kQuiet = [](int, const std::string&, const Json&) {};

std::shared_ptr<const Json> catalog_of(const std::string& services) {
    return std::make_shared<const Json>(Json{{"services", lapilli::json::parse(services)}});
}

struct Fixture {
    test::TempDir dir;
    test::FakeEnv env;
    std::unique_ptr<db::SharedDatabase> database;
    std::unique_ptr<log::LogService> logs;
    std::unique_ptr<be::ApiRouter> router;
    std::vector<std::string> messages;
    long long now = kNow;
    int ids = 0;

    Fixture() {
        const std::string path = dir.file("excubitor.sqlite");
        {
            db::Database create(path, true);
            db::ensure_excubitor_schema(create);
            create.run("INSERT INTO hosts (id, hostname, name) VALUES ('h', 'pc', 'pc')");
            create.run("INSERT INTO services (id, code, name, catalog_snapshot) VALUES ('s', 'alpha', 'Alpha', '{}')");
            create.run("INSERT INTO service_instances (id, service_id, host_id, state) VALUES ('i', 's', 'h', 'running')");
        }
        database = std::make_unique<db::SharedDatabase>(path);
        env.set("VESTIGIUM_LOGS_DIR", dir.file("logs"));
        log::LogServiceOptions options;
        options.env = &env;
        options.root = dir.str();
        options.executable_dir = dir.str();
        options.process_log_dir = dir.file("process-logs");
        options.database = database.get();
        options.catalog = [] { return catalog_of(R"([{"code":"alpha"}])"); };
        options.now_ms = [this] { return now; };
        options.new_id = [this] { return "id-" + std::to_string(++ids); };
        options.log = [](const std::string&, int, const std::string&, const Json&) {};
        logs = std::make_unique<log::LogService>(std::move(options));
        be::ApiRouterOptions router_options;
        router_options.log = kQuiet;
        router_options.new_id = [] { return std::string("id"); };
        router_options.now_ms = [] { return 0LL; };
        router = std::make_unique<be::ApiRouter>(router_options);
        be::LogRoutesDeps deps;
        deps.logs = logs.get();
        deps.database = database.get();
        deps.now_ms = [this] { return now; };
        deps.new_id = [this] { return "id-" + std::to_string(++ids); };
        deps.log = [this](int, const std::string& message, const Json&) { messages.push_back(message); };
        be::add_log_routes(*router, deps);
    }

    be::LocalResponse ask(const std::string& target, const std::string& method = "GET", const std::string& body = "") {
        be::LocalRequest request;
        request.method = method;
        request.target = target;
        const auto mark = target.find('?');
        request.path = target.substr(0, mark);
        request.query = mark == std::string::npos ? "" : target.substr(mark + 1);
        request.headers = {{"Host", "127.0.0.1:17332"}, {"Content-Type", "application/json"}};
        request.body = body;
        request.remote_address = "127.0.0.1";
        auto response = router->handle(request);
        LAPILLI_CHECK(response.has_value());
        return std::move(*response);
    }
    std::string text(const std::string& target, const std::string& method = "GET", const std::string& body = "") {
        const auto response = ask(target, method, body);
        return std::to_string(response.status) + " " + response.body;
    }
    std::string value(const std::string& sql) {
        return database->with([&sql](db::Database& db) { return lapilli::json::stringify(db.objects(sql)); });
    }
};

struct Recorder : be::StreamWriter {
    std::mutex mutex;
    std::string text;
    std::atomic<bool> alive{true};
    bool write(std::string_view piece) override {
        std::lock_guard lock(mutex);
        text += piece;
        return alive;
    }
    bool open() override { return alive; }
    bool has(const std::string& part) {
        std::lock_guard lock(mutex);
        return text.find(part) != std::string::npos;
    }
};

bool eventually(const std::function<bool()>& done) {
    for (int i = 0; i < 500; ++i) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

} // namespace

LAPILLI_TEST("levels are read from the channel and the text") {
    LAPILLI_CHECK_EQ(log::infer_level("stderr", "info: fine").value_or("-"), "error");
    LAPILLI_CHECK_EQ(log::infer_level("stdout", "a FATAL error").value_or("-"), "fatal");
    LAPILLI_CHECK_EQ(log::infer_level("stdout", "Traceback (most recent)").value_or("-"), "error");
    LAPILLI_CHECK_EQ(log::infer_level("stdout", "[Warning] slow").value_or("-"), "warn");
    LAPILLI_CHECK_EQ(log::infer_level("stdout", "information, errors, warned").value_or("-"), "-");
}

LAPILLI_TEST("the ring buffers keep the newest lines") {
    log::LogBus bus;
    bus.configure({2, 3});
    for (const char* text : {"1", "2", "3"}) bus.publish({"alpha", "stdout", 5, text});
    bus.publish({"beta", "stdout", 6, "4"});
    LAPILLI_CHECK_EQ(bus.recent_of("alpha", 10).size(), std::size_t{2});
    LAPILLI_CHECK_EQ(bus.recent_of("alpha", 10)[0].line.line, "3");
    LAPILLI_CHECK_EQ(bus.recent(std::nullopt, 10).size(), std::size_t{3});
    LAPILLI_CHECK_EQ(bus.recent(std::set<std::string>{"beta"}, 10).size(), std::size_t{1});
    LAPILLI_CHECK_EQ(lapilli::json::stringify(bus.recent(std::nullopt, 1)[0].to_json()),
                     R"({"id":4,"code":"beta","channel":"stdout","ts":6,"level":null,"line":"4"})");
    bus.configure({1, 1});
    LAPILLI_CHECK_EQ(bus.recent(std::nullopt, 10).size(), std::size_t{1});
    LAPILLI_CHECK_EQ(bus.recent_of("alpha", 10).size(), std::size_t{1});
}

LAPILLI_TEST("process logs are followed from where the last run stopped") {
    test::TempDir dir;
    std::vector<log::LogLine> lines;
    const auto options = [&] {
        return log::ProcessLogTailOptions{dir.str(), [&lines](const log::LogLine& line) { lines.push_back(line); }, [] { return kNow; }, kQuiet, 40};
    };
    const auto catalog = catalog_of(R"([{"code":"alpha"}])");
    write(dir.file("alpha.out.log"), "one\r\ntwo\nhal");
    write(dir.file("alpha.err.log"), "bad\n");
    {
        log::ProcessLogTail tail(options());
        tail.refresh(*catalog);
        tail.tick();
        LAPILLI_CHECK_EQ(texts(lines), "alpha/stderr:bad;alpha/stdout:one;alpha/stdout:two;");
    }
    // The half line was not counted as read.
    lines.clear();
    write(dir.file("alpha.out.log"), "f\n" + std::string(50, 'x') + "\nshort\n", true);
    {
        log::ProcessLogTail tail(options());
        tail.refresh(*catalog);
        tail.tick();
        LAPILLI_CHECK_EQ(texts(lines), "alpha/stdout:half;alpha/stdout:short;");
        lines.clear();
        write(dir.file("alpha.out.log"), "new\n");  // rotated
        tail.tick();
        LAPILLI_CHECK_EQ(texts(lines), "alpha/stdout:new;");
        lines.clear();
        tail.refresh(*catalog_of("[]"));
        write(dir.file("alpha.out.log"), "gone\n", true);
        tail.tick();
        LAPILLI_CHECK_EQ(texts(lines), "");
    }
    const auto state = lapilli::fs::read_file(lapilli::fs::from_utf8(dir.file(".observer-offsets.json")), 1000);
    const Json offsets = lapilli::json::parse(state.bytes);
    LAPILLI_CHECK_EQ(offsets["version"].get<int>(), 1);
    LAPILLI_CHECK_EQ(offsets["offsets"][node_path::join(dir.str(), "alpha.out.log")].get<int>(), 4);
}

LAPILLI_TEST("a process log line that could not be published comes again") {
    test::TempDir dir;
    write(dir.file("alpha.out.log"), "one\n");
    int calls = 0;
    log::ProcessLogTail tail({dir.str(), [&calls](const log::LogLine&) { if (++calls == 1) throw std::runtime_error("busy"); }, [] { return kNow; }, kQuiet});
    tail.refresh(*catalog_of(R"([{"code":"alpha"}])"));
    tail.tick();
    tail.tick();
    tail.tick();
    LAPILLI_CHECK_EQ(calls, 2);
}

LAPILLI_TEST("day files are followed from their end and into the next day") {
    test::TempDir dir;
    std::vector<log::LogLine> lines;
    long long now = kNow;
    log::DayFileTail tail({dir.file("logs"), dir.str(), [&lines](const log::LogLine& line) { lines.push_back(line); }, [&now] { return now; }, kQuiet});
    write(dir.file("logs/alpha/2026-01-02.jsonl"), record(1, "old"));
    tail.refresh(*catalog_of(R"([{"code":"own","log_path":"elsewhere"}])"));
    LAPILLI_CHECK_EQ(tail.codes().size(), std::size_t{2});
    write(dir.file("logs/alpha/2026-01-02.jsonl"), record(7, "new", "info", "stderr") + "plain\n", true);
    write(dir.file("elsewhere/2026-01-02.jsonl"), record(8, "own line"));
    tail.tick();
    LAPILLI_CHECK_EQ(texts(lines), "alpha/stderr:new;alpha/stdout:plain;own/stdout:own line;");
    LAPILLI_CHECK_EQ(lines[0].ts, 7LL);
    lines.clear();
    write(dir.file("logs/alpha/2026-01-02.jsonl"), record(9, "late"), true);
    now += kDay;
    write(dir.file("logs/alpha/2026-01-03.jsonl"), record(10, "morning"));
    tail.tick();
    LAPILLI_CHECK_EQ(texts(lines), "alpha/stdout:late;alpha/stdout:morning;");
    // A folder that appears later is found within ten ticks.
    write(dir.file("logs/beta/2026-01-03.jsonl"), "");
    for (int i = 0; i < 10; ++i) tail.tick();
    LAPILLI_CHECK_EQ(tail.codes().size(), std::size_t{3});
}

LAPILLI_TEST("error rules open one task per rule and service") {
    Fixture f;
    f.database->with([&f](db::Database& db) {
        log::seed_default_rules(db, [&f] { return "rule-" + std::to_string(++f.ids); });
        log::seed_default_rules(db, [&f] { return "rule-" + std::to_string(++f.ids); });
        db.run("INSERT INTO error_rules (id, name, pattern, pattern_type, severity) VALUES ('bad', 'bad', '(', 'regex', 'error')");
        db.run("INSERT INTO error_rules (id, name, pattern, pattern_type, severity, service_codes) VALUES ('only', 'only', 'boom', 'keyword', 'warn', '[\"beta\"]')");
    });
    LAPILLI_CHECK_EQ(f.value("SELECT COUNT(*) AS n FROM error_rules"), R"([{"n":11}])");
    std::vector<std::string> warned;
    log::ErrorDetector detector({f.database.get(), [&f] { return "task-" + std::to_string(++f.ids); }, [] { return kNow; },
                                 [&warned](int level, const std::string& message, const Json&) { if (level >= 40) warned.push_back(message); }});
    detector.on_line({"alpha", "stderr", kNow, "connect econnrefused 127.0.0.1:1 boom"});
    detector.on_line({"alpha", "stderr", kNow, "ECONNREFUSED again"});
    detector.on_line({"alpha", "stderr", kNow, "Uncaught  TypeError: x"});
    detector.on_line({"unknown", "stderr", kNow, "ECONNREFUSED"});
    LAPILLI_CHECK_EQ(warned.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(f.value("SELECT summary, severity, state, occurrence_count, log_excerpt FROM error_tasks ORDER BY summary"),
                     R"json([{"summary":"[ECONNREFUSED] connect econnrefused 127.0.0.1:1 boom","severity":"warn","state":"open","occurrence_count":2,)json"
                     R"json("log_excerpt":"connect econnrefused 127.0.0.1:1 boom"},{"summary":"[Uncaught exception] Uncaught  TypeError: x",)json"
                     R"json("severity":"fatal","state":"open","occurrence_count":1,"log_excerpt":"Uncaught  TypeError: x"}])json");
    // A closed task stays closed; the next hit opens another.
    f.database->with([](db::Database& db) { db.run("UPDATE error_tasks SET state = 'resolved'"); });
    detector.on_line({"alpha", "stderr", kNow, "ECONNREFUSED"});
    LAPILLI_CHECK_EQ(f.value("SELECT COUNT(*) AS n FROM error_tasks"), R"([{"n":3}])");
}

LAPILLI_TEST("timestamps are read like date parse") {
    const auto read = [](const std::string& text) { return log::parse_timestamp(text).value_or(-1); };
    LAPILLI_CHECK_EQ(read("1767312010000"), 1767312010000.0);
    LAPILLI_CHECK_EQ(read("2026-01-02T00:00:10Z"), 1767312010000.0);
    LAPILLI_CHECK_EQ(read("2026-01-02T09:00:10.250+09:00"), 1767312010250.0);
    LAPILLI_CHECK_EQ(read("2026-01-02"), 1767312000000.0);
    for (const char* wrong : {"", "yesterday", "2026-02-30", "2026-01-02T25:00Z", "-5"}) LAPILLI_CHECK_EQ(read(wrong), -1.0);
}

LAPILLI_TEST("past logs are searched newest first") {
    test::TempDir dir;
    write(dir.file("logs/alpha/2026-01-01.jsonl"), record(kNow - kDay, "Alpha one") + "not json\n" + record(kNow - kDay + 5, "alpha two", "error"));
    write(dir.file("logs/alpha/2026-01-02.jsonl"), record(kNow, "alpha three"));
    write(dir.file("logs/beta/2026-01-02.jsonl"), record(kNow + 1, "beta four"));
    const auto none = []() -> const log::DuckDbLibrary& { throw log::DuckDbError("not wanted"); };
    const auto ask = [&](log::LogQuery query) {
        if (query.to == 0) query.to = static_cast<double>(kNow + kDay);
        std::string out;
        for (const auto& line : log::query_logs(dir.file("logs"), query, none)) out += line.code + ":" + line.line + ";";
        return out;
    };
    LAPILLI_CHECK_EQ(ask({}), "beta:beta four;alpha:alpha three;alpha:alpha two;alpha:Alpha one;");
    log::LogQuery query;
    query.limit = 2;
    LAPILLI_CHECK_EQ(ask(query), "beta:beta four;alpha:alpha three;");
    query.limit = 10;
    query.codes = std::set<std::string>{"alpha"};
    query.contains = "ALPHA t";
    LAPILLI_CHECK_EQ(ask(query), "alpha:alpha three;alpha:alpha two;");
    query.level = "error";
    LAPILLI_CHECK_EQ(ask(query), "alpha:alpha two;");
    query.from = static_cast<double>(kNow);
    LAPILLI_CHECK_EQ(ask(query), "");
}

LAPILLI_TEST("the query route checks its parameters") {
    Fixture f;
    LAPILLI_CHECK_EQ(f.text("/api/v1/logs/query?from=&limit=0.5"),
                     R"json(400 {"error":"invalid_query","issues":[{"code":"too_small","minimum":1,"type":"string","inclusive":true,"exact":false,)json"
                     R"json("message":"String must contain at least 1 character(s)","path":["from"]},{"code":"invalid_type","expected":"string",)json"
                     R"json("received":"undefined","path":["to"],"message":"Required"},{"code":"invalid_type","expected":"integer","received":"float",)json"
                     R"json("message":"Expected integer, received float","path":["limit"]}]})json");
    LAPILLI_CHECK_EQ(f.text("/api/v1/logs/query?from=5&to=4"), R"(400 {"error":"invalid_time_range"})");
    LAPILLI_CHECK_EQ(f.text("/api/v1/logs/query?from=5&to=soon"), R"(400 {"error":"invalid_time_range"})");
    LAPILLI_CHECK_EQ(f.text("/api/v1/logs/query?from=5&to=9"), R"(200 {"logs":[]})");
    write(f.dir.file("logs/alpha/2026-01-01.parquet"), "not parquet");
    LAPILLI_CHECK_EQ(f.text("/api/v1/logs/query?from=2026-01-01&to=2026-01-02"), R"(500 {"error":"log_query_failed"})");
    LAPILLI_CHECK_EQ(f.messages.size(), std::size_t{1});
}

LAPILLI_TEST("recent and llm logs are answered") {
    Fixture f;
    f.logs->bus().publish({"alpha", "stdout", 5, "hello"});
    f.logs->bus().publish({"beta", "stderr", 6, "oops"});
    LAPILLI_CHECK_EQ(f.text("/api/v1/services/alpha/logs/recent"),
                     R"(200 {"logs":[{"id":1,"code":"alpha","channel":"stdout","ts":5,"level":null,"line":"hello"}]})");
    LAPILLI_CHECK_EQ(f.text("/api/v1/logs/recent?limit=1"),
                     R"(200 {"logs":[{"id":2,"code":"beta","channel":"stderr","ts":6,"level":"error","line":"oops"}]})");
    LAPILLI_CHECK_EQ(f.text("/api/v1/logs/recent?codes=gamma"), R"(200 {"logs":[]})");
    LAPILLI_CHECK_EQ(lapilli::json::stringify(be::last_log_view(f.logs->bus(), "beta")), R"({"at":6,"level":"error","line":"oops"})");
    LAPILLI_CHECK(be::last_log_view(f.logs->bus(), "gamma").is_null());

    write(f.dir.file("logs/alpha/2026-01-01.jsonl"), record(3, "older", "info", "llm"));
    write(f.dir.file("logs/alpha/2026-01-02.jsonl"), record(4, "asked", "info", "llm") + record(5, "other"));
    const std::string both = R"(200 {"logs":[{"ts":4,"level":"info","service":"alpha","channel":"llm","msg":"asked"},)"
                             R"({"ts":3,"level":"info","service":"alpha","channel":"llm","msg":"older"}]})";
    LAPILLI_CHECK_EQ(f.text("/api/v1/logs/llm"), both);
    write(f.dir.file("logs/alpha/2026-01-02.jsonl"), record(6, "newer", "info", "llm"), true);
    LAPILLI_CHECK_EQ(f.text("/api/v1/logs/llm"), both);  // five seconds from memory
    f.now += 5000;
    LAPILLI_CHECK(f.text("/api/v1/logs/llm?codes=alpha&limit=1").find("newer") != std::string::npos);
    LAPILLI_CHECK(f.text("/api/v1/logs/llm").find("newer") != std::string::npos);
}

LAPILLI_TEST("live lines are streamed to whoever asked for them") {
    Fixture f;
    const auto response = f.ask("/api/v1/logs?codes=beta,alpha,beta");
    LAPILLI_CHECK_EQ(response.content_type, "text/event-stream");
    Recorder writer;
    std::thread reader([&] { response.stream(writer); });
    LAPILLI_CHECK(eventually([&] { return writer.has("event: open\ndata: {\"codes\":[\"beta\",\"alpha\"]}\n\n"); }));
    f.logs->bus().publish({"gamma", "stdout", kNow, "not this"});
    f.logs->bus().publish({"alpha", "stdout", kNow, "this"});
    const bool arrived = eventually([&] {
        return writer.has("event: log\ndata: {\"code\":\"alpha\",\"channel\":\"stdout\",\"ts\":\"2026-01-02T00:00:10.000Z\",\"line\":\"this\"}\n\n");
    });
    writer.alive = false;
    reader.join();
    LAPILLI_CHECK(arrived);
    LAPILLI_CHECK(!writer.has("not this"));
    // Nobody listens any more.
    f.logs->bus().publish({"alpha", "stdout", kNow, "after"});
    LAPILLI_CHECK(!writer.has("after"));
}

LAPILLI_TEST("error tasks and rules are kept through the routes") {
    Fixture f;
    f.database->with([](db::Database& db) {
        db.run("INSERT INTO error_tasks (id, service_instance_id, severity, summary, first_seen_at, last_seen_at) VALUES ('t', 'i', 'error', 'sum', 1, 2)");
    });
    LAPILLI_CHECK(f.text("/api/v1/error-tasks?state=open").find(R"("service_code":"alpha","service_name":"Alpha"}]})") != std::string::npos);
    LAPILLI_CHECK_EQ(f.text("/api/v1/error-tasks?state=ack"), R"(200 {"tasks":[]})");
    LAPILLI_CHECK_EQ(f.text("/api/v1/error-tasks/t", "PATCH", R"({"state":"snoozed","note":"later","snooze_until":"2026-01-02T00:00:10Z"})"), R"(200 {"ok":true})");
    LAPILLI_CHECK_EQ(f.text("/api/v1/error-tasks/t", "PATCH", R"({"state":"ack"})"), R"(200 {"ok":true})");
    LAPILLI_CHECK_EQ(f.value("SELECT state, note, snooze_until, triaged_by, triaged_at FROM error_tasks"),
                     R"([{"state":"ack","note":"later","snooze_until":1767312010000,"triaged_by":"anonymous","triaged_at":1767312010000}])");
    LAPILLI_CHECK_EQ(f.ask("/api/v1/error-tasks/t", "PATCH", R"({"state":"done"})").status, 400);
    LAPILLI_CHECK_EQ(f.text("/api/v1/error-tasks/none", "PATCH", R"({"state":"ack"})"), R"(404 {"error":"not_found"})");
    LAPILLI_CHECK_EQ(f.ask("/api/v1/error-tasks/t", "PATCH", R"({"snooze_until":"soon"})").status, 400);
    LAPILLI_CHECK_EQ(f.text("/api/v1/error-rules", "POST", R"({"name":"n","pattern":"p","service_codes":["a"]})"), R"(200 {"ok":true,"id":"id-1"})");
    LAPILLI_CHECK_EQ(f.ask("/api/v1/error-rules", "POST", R"({"name":"n"})").status, 400);
    // A pattern that cannot be read would be kept and never used.
    LAPILLI_CHECK_EQ(f.text("/api/v1/error-rules", "POST", R"({"name":"n","pattern":"(open"})"),
                     R"(400 {"error":"invalid_body","detail":{"formErrors":[],"fieldErrors":{"pattern":["Invalid regular expression"]}}})");
    LAPILLI_CHECK_EQ(f.value("SELECT COUNT(*) AS n FROM error_rules"), R"([{"n":1}])");
    // Named first: MSVC cannot turn a raw string with a backslash into the text of a failed check.
    const std::string saved = R"([{"name":"n","pattern":"p","pattern_type":"regex","severity":"error","service_codes":"[\"a\"]"}])";
    LAPILLI_CHECK_EQ(f.value("SELECT name, pattern, pattern_type, severity, service_codes FROM error_rules"), saved);
    LAPILLI_CHECK(f.text("/api/v1/error-rules").rfind(R"(200 {"rules":[{"id":"id-1",)", 0) == 0);
}

LAPILLI_TEST("an error task that was put off is open again when its time has come") {
    Fixture f;
    f.database->with([](db::Database& db) {
        for (const char* id : {"due", "later", "always", "again"}) {
            db.run("INSERT INTO error_tasks (id, service_instance_id, severity, summary, first_seen_at, last_seen_at) VALUES (?1, 'i', 'error', 'sum', 1, 2)", {std::string(id)});
        }
    });
    const auto put_off = [&f](const std::string& id, const std::string& until) {
        Json change{{"state", "snoozed"}};
        if (!until.empty()) change["snooze_until"] = until;
        LAPILLI_CHECK_EQ(f.ask("/api/v1/error-tasks/" + id, "PATCH", lapilli::json::stringify(change)).status, 200);
    };
    put_off("due", "2026-01-02T00:00:09Z");
    put_off("later", "2026-01-03T00:00:00Z");
    put_off("always", "");
    put_off("again", "2026-01-02T00:00:09Z");
    put_off("again", "");
    LAPILLI_CHECK_EQ(log::wake_snoozed_tasks(*f.database, kNow), 1);
    LAPILLI_CHECK_EQ(f.value("SELECT id FROM error_tasks WHERE state = 'open'"), R"([{"id":"due"}])");
    LAPILLI_CHECK_EQ(log::wake_snoozed_tasks(*f.database, kNow), 0);
}

LAPILLI_TEST("the service follows logs and applies the rules") {
    Fixture f;
    write(f.dir.file("process-logs/alpha.err.log"), "Cannot find module 'x'\n");
    f.logs->start();
    LAPILLI_CHECK(eventually([&] { return !f.logs->bus().recent_of("alpha", 1).empty(); }));
    f.logs->stop();
    LAPILLI_CHECK_EQ(f.value("SELECT summary FROM error_tasks"), R"([{"summary":"[Cannot find module] Cannot find module 'x'"}])");
}

LAPILLI_TEST("the hour of the daily packing") {
    LAPILLI_CHECK_EQ(log::ms_until_utc_hour(18, kNow), 18 * 3600000LL - 10000);
    LAPILLI_CHECK_EQ(log::ms_until_utc_hour(0, kNow), kDay - 10000);
    LAPILLI_CHECK_EQ(log::ms_until_utc_hour(0, kNow - 10000), kDay);
}

LAPILLI_TEST("ended days are packed searched and swept") {
    test::TempDir dir;
    const auto candidates = log::DuckDbLibrary::candidates(env::process_reader(), EXCUBITOR_SOURCE_DIR, dir.str());
    std::unique_ptr<log::DuckDbLibrary> library;
    try {
        library = std::make_unique<log::DuckDbLibrary>(candidates);
    } catch (const log::DuckDbError& error) {
        LAPILLI_CHECK(!env::get("EXCUBITOR_DUCKDB_LIBRARY").has_value());
        std::printf("Parquet not tested: %s\n", error.what());
        return;
    }
    const auto duckdb = [&library]() -> const log::DuckDbLibrary& { return *library; };
    std::vector<std::string> failures;
    const auto failed = [&failures](const std::string& code, const std::string& error) { failures.push_back(code + ": " + error); };
    const std::string root = dir.file("it's logs");
    write(root + "/alpha/2026-01-01.jsonl", record(kNow - kDay, "Größe 一") + record(kNow - kDay + 1, "two", "error"));
    write(root + "/alpha/2026-01-02.jsonl", record(kNow, "today"));
    write(root + "/empty/2026-01-01.jsonl", "");
    write(root + "/clash/2026-01-01.jsonl", record(1, "x"));
    write(root + "/clash/2026-01-01.parquet", "broken");
    write(root + "/alpha/2025-09-01.parquet", "old");
    const auto summary = log::compact_previous_day(root, kNow, duckdb, failed);
    LAPILLI_CHECK_EQ(summary.date, "2026-01-01");
    LAPILLI_CHECK_EQ(summary.compacted, 1);
    LAPILLI_CHECK_EQ(summary.failed + summary.skipped, 2);
    LAPILLI_CHECK(!log::file_size(root + "/alpha/2026-01-01.jsonl"));
    LAPILLI_CHECK(log::file_size(root + "/alpha/2026-01-01.parquet"));
    LAPILLI_CHECK(log::file_size(root + "/clash/2026-01-01.jsonl"));

    log::LogQuery query;
    query.codes = std::set<std::string>{"alpha"};
    query.from = static_cast<double>(kNow - kDay);
    query.to = static_cast<double>(kNow);
    const auto text = [&] {
        std::string out;
        for (const auto& line : log::query_logs(root, query, duckdb)) out += lapilli::json::stringify(line.to_json()) + "\n";
        return out;
    };
    LAPILLI_CHECK_EQ(text(), "{\"code\":\"alpha\",\"ts\":1767312010000,\"level\":\"info\",\"channel\":\"app\",\"line\":\"today\"}\n"
                             "{\"code\":\"alpha\",\"ts\":1767225610001,\"level\":\"error\",\"channel\":\"app\",\"line\":\"two\"}\n"
                             "{\"code\":\"alpha\",\"ts\":1767225610000,\"level\":\"info\",\"channel\":\"app\",\"line\":\"Größe 一\"}\n");
    query.contains = "TWO";
    query.level = "error";
    LAPILLI_CHECK_EQ(text(), "{\"code\":\"alpha\",\"ts\":1767225610001,\"level\":\"error\",\"channel\":\"app\",\"line\":\"two\"}\n");
    LAPILLI_CHECK_EQ(log::sweep_parquet_retention(root, 90, kNow), 1);
    LAPILLI_CHECK(!log::file_size(root + "/alpha/2025-09-01.parquet"));
}
