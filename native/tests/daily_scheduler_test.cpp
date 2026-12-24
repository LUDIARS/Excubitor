// Domain: update
// Stage 3d-3b: the daily update put together. notify.test.ts and the Discord webhook's checks,
// the scheduler (a due day, a skipped repository, an interrupted run recovered at start, a failed
// recovery that turns the option off), and createDailyRuntime over fake supervisor hooks.
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"

#include "daily/daily_runtime.hpp"
#include "daily/daily_scheduler.hpp"
#include "daily/daily_store.hpp"
#include "db/excubitor_schema.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

namespace dl = excubitor::daily;
namespace db = excubitor::db;
using lapilli::Json;
using namespace std::chrono_literals;

namespace {

std::string throws(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "";
}

std::string joined(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) out += (out.empty() ? "" : ",") + item;
    return out;
}

std::vector<std::string> statuses(const Json& run) {
    std::vector<std::string> out;
    for (const auto& event : run["events"]) out.push_back(event["status"].get<std::string>());
    return out;
}

struct TempRoot {
    std::filesystem::path path;
    TempRoot() {
        path = std::filesystem::temp_directory_path() / ("excubitor-sched-" + lapilli::crypto::random_hex(8));
        std::filesystem::create_directories(path / "Repo" / ".git");
        path = std::filesystem::canonical(path);
    }
    ~TempRoot() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    [[nodiscard]] std::string str() const { return lapilli::fs::to_utf8(path); }
};

/** A scheduler over an in-memory DB and a transaction with fake git. */
struct Harness {
    db::Database database{":memory:", true};
    dl::DailyStore store{database};
    TempRoot root;
    std::vector<std::string> notified;
    std::vector<std::string> drains;
    int prepares = 0;
    bool prepare_fails = false;
    bool rollback_fails = false;

    Harness() { db::ensure_excubitor_schema(database); }

    dl::DailyScheduler scheduler() {
        dl::DailySchedulerOptions options;
        options.store = &store;
        options.root = root.str();
        options.self_root = root.str() + "/Excubitor";
        options.runtime.catalog = [] { return Json{{"services", Json::array()}}; };
        options.drain_controls = [this] { drains.push_back("drain"); };
        // 2026-10-05T21:10Z = 06:10 in Tokyo.
        options.now = [] {
            return std::chrono::sys_days{std::chrono::year{2026} / 10 / 5} + 21h + 10min;
        };
        options.now_iso = [] { return std::string("2026-10-05T21:10:00.000Z"); };
        int ids = 0;
        options.new_id = [ids]() mutable { return "run-" + std::to_string(++ids); };
        options.notify = [this](Json& run, const std::string& detail) {
            notified.push_back(detail);
            run["notification"] = "noted";
        };
        options.transaction = [this] {
            dl::DailyTransactionDeps deps;
            deps.runtime.catalog = [] { return Json{{"services", Json::array()}}; };
            deps.runtime.running = [](const Json&) { return false; };
            deps.runtime.start = [](const Json&) {};
            deps.runtime.stop = [](const Json&) {};
            deps.runtime.healthy = [](const Json&) { return true; };
            deps.command = [this](const std::string&, const std::vector<std::string>& args, const std::string&, std::chrono::milliseconds,
                                  bool) {
                if (rollback_fails && args.at(0) == "reset") throw std::runtime_error("git: exit 1");
                return std::string();
            };
            deps.prepare = [this](const std::string&) {
                ++prepares;
                if (prepare_fails) throw std::runtime_error("local changes: skipped without overwriting");
                return dl::PreparedRepository{"main", "same", "same"};
            };
            deps.assert_expected = [](const std::string&, const std::string&, const std::vector<std::string>&) {};
            deps.build = [](const std::string&, const Json&) {};
            deps.save = [this](const Json& run) { store.save_run(run); };
            deps.wait_healthy = [](const std::vector<Json>&) {};
            return std::make_unique<dl::DailyTransaction>(deps);
        };
        return dl::DailyScheduler(options);
    }

    Json last_run() {
        const auto rows = database.all("SELECT payload FROM daily_update_runs ORDER BY started_at DESC, id DESC LIMIT 1");
        return rows.empty() ? Json() : lapilli::json::parse(db::as_text(rows[0][0]).value_or(""));
    }
};

lapilli::http::ClientResponse response(int status) {
    lapilli::http::ClientResponse out;
    out.status = status;
    return out;
}

} // namespace

LAPILLI_TEST("discord: the webhook URL is checked and normalised") {
    LAPILLI_CHECK_EQ(dl::normalize_discord_webhook_url(" https://Discord.com/api/webhooks/123/aB-_.9?wait=true#frag "),
                     std::string("https://discord.com/api/webhooks/123/aB-_.9"));
    LAPILLI_CHECK_EQ(throws([] { dl::normalize_discord_webhook_url("http://discord.com/api/webhooks/1/a"); }),
                     std::string("Discord webhook must use HTTPS"));
    LAPILLI_CHECK_EQ(throws([] { dl::normalize_discord_webhook_url("https://evil.example/api/webhooks/1/a"); }),
                     std::string("Discord webhook host is not allowed"));
    LAPILLI_CHECK_EQ(throws([] { dl::normalize_discord_webhook_url("https://discord.com/api/other/1/a"); }),
                     std::string("Discord webhook path is invalid"));
    const Json store = lapilli::json::parse(
        R"({"settings":{"notifications":{"discord":{"webhookUrl":"https://discord.com/api/webhooks/9/t","enabled":false}}}})");
    const auto stored = dl::discord_config(std::nullopt, store);
    LAPILLI_CHECK(stored.has_value());
    LAPILLI_CHECK(!stored->enabled);
    const auto from_env = dl::discord_config(std::string("https://ptb.discord.com/api/webhooks/1/env"), store);
    LAPILLI_CHECK_EQ(from_env->webhook_url, std::string("https://ptb.discord.com/api/webhooks/1/env"));
    LAPILLI_CHECK(!dl::discord_config(std::nullopt, Json::object()));
}

LAPILLI_TEST("discord: the message body, its limit and a failed delivery") {
    lapilli::http::ClientRequest seen;
    const auto fetch = [&seen](const lapilli::http::ClientRequest& request) {
        seen = request;
        return response(204);
    };
    dl::send_discord_webhook("https://discord.com/api/webhooks/1/t", "  " + std::string(2100, 'x') + "  ", fetch);
    LAPILLI_CHECK_EQ(seen.method, std::string("POST"));
    LAPILLI_CHECK(seen.redirect == lapilli::http::RedirectMode::error);
    const Json body = lapilli::json::parse(seen.body);
    LAPILLI_CHECK_EQ(body["content"].get<std::string>().size(), std::size_t{2000});
    LAPILLI_CHECK_EQ(lapilli::json::stringify(body["allowed_mentions"]), std::string(R"({"parse":[]})"));
    LAPILLI_CHECK_EQ(throws([&] { dl::send_discord_webhook("https://discord.com/api/webhooks/1/t", "   ", fetch); }),
                     std::string("Discord notification content is empty"));
    LAPILLI_CHECK_EQ(throws([] {
                         dl::send_discord_webhook("https://discord.com/api/webhooks/1/t", "hi",
                                                  [](const lapilli::http::ClientRequest&) { return response(500); });
                     }),
                     std::string("Discord webhook failed with HTTP 500"));
}

LAPILLI_TEST("notify: the critical error task and the delivery outcome") {
    db::Database database(":memory:", true);
    db::ensure_excubitor_schema(database);
    Json run = dl::new_daily_run("r1", "2026-10-06", "t");
    dl::DailyNotifyDeps deps;
    deps.database = &database;
    deps.hostname = "MELPOT";
    deps.now_ms = [] { return 1000LL; };
    deps.discord = [] { return std::optional<dl::DiscordConfig>(); };
    dl::notify_daily_failure(run, "git: exit 1", deps);
    LAPILLI_CHECK_EQ(run["notification"], Json("Error recorded in Errors; Discord notifications are not configured/enabled"));
    const auto rows = database.all("SELECT id, severity, summary, log_excerpt, state FROM error_tasks");
    LAPILLI_CHECK_EQ(rows.size(), std::size_t{1});
    LAPILLI_CHECK(db::as_text(rows[0][0]) == std::string("daily-update:r1"));
    LAPILLI_CHECK(db::as_text(rows[0][1]) == std::string("critical"));
    LAPILLI_CHECK(db::as_text(rows[0][2]) == std::string("[MELPOT] Daily update recovery failed; automatic updates disabled"));
    deps.discord = [] { return std::optional<dl::DiscordConfig>(dl::DiscordConfig{.webhook_url = "https://discord.com/api/webhooks/1/t"}); };
    deps.fetch = [](const lapilli::http::ClientRequest&) { return response(204); };
    dl::notify_daily_failure(run, "again", deps);
    LAPILLI_CHECK_EQ(run["notification"], Json("Discord delivered"));
    deps.fetch = [](const lapilli::http::ClientRequest&) -> lapilli::http::ClientResponse { throw std::runtime_error("offline"); };
    dl::notify_daily_failure(run, "again", deps);
    LAPILLI_CHECK_EQ(run["notification"], Json("Error recorded in Errors; Discord delivery failed"));
    LAPILLI_CHECK_EQ(database.all("SELECT 1 FROM error_tasks").size(), std::size_t{1});
}

LAPILLI_TEST("scheduler: a due day updates each repository once; the day is not run twice") {
    Harness h;
    h.store.save_settings({true, "06:00", "Asia/Tokyo"});
    auto scheduler = h.scheduler();
    scheduler.tick();
    Json run = h.last_run();
    LAPILLI_CHECK_EQ(run["status"], Json("succeeded"));
    LAPILLI_CHECK_EQ(joined(statuses(run)), std::string("unchanged"));
    LAPILLI_CHECK_EQ(h.drains.size(), std::size_t{1});
    scheduler.tick();
    LAPILLI_CHECK_EQ(h.prepares, 1);
    LAPILLI_CHECK_EQ(h.database.all("SELECT 1 FROM daily_update_runs").size(), std::size_t{1});
}

LAPILLI_TEST("scheduler: disabled does nothing; a repository that cannot be prepared is skipped") {
    Harness h;
    auto scheduler = h.scheduler();
    scheduler.tick();
    LAPILLI_CHECK_EQ(h.database.all("SELECT 1 FROM daily_update_runs").size(), std::size_t{0});
    h.store.save_settings({true, "06:00", "Asia/Tokyo"});
    h.prepare_fails = true;
    scheduler.tick();
    const Json run = h.last_run();
    LAPILLI_CHECK_EQ(run["status"], Json("failed"));
    LAPILLI_CHECK_EQ(joined(statuses(run)), std::string("skipped"));
    LAPILLI_CHECK_EQ(run["events"][0]["detail"], Json("local changes: skipped without overwriting"));
}

LAPILLI_TEST("scheduler: an interrupted run is rolled back at start, before any new day") {
    Harness h;
    auto begun = h.store.begin_run("2026-10-04", "old-run", "t");
    (*begun)["checkpoint"] = Json{{"branch", "main"}, {"before", "a"}, {"after", "b"}, {"path", h.root.str() + "/Repo"},
                                  {"services", Json::array()}, {"running", Json::array()}, {"phase", "updating"}};
    h.store.save_run(*begun);
    auto scheduler = h.scheduler();
    scheduler.start();
    scheduler.close();
    const auto rows = h.database.all("SELECT payload FROM daily_update_runs WHERE id='old-run'");
    const Json run = lapilli::json::parse(db::as_text(rows[0][0]).value_or(""));
    LAPILLI_CHECK_EQ(joined(statuses(run)), std::string("rolled-back,interrupted"));
    LAPILLI_CHECK_EQ(run["status"], Json("failed"));
    LAPILLI_CHECK(run["checkpoint"].is_null());
    LAPILLI_CHECK(!h.store.active_run());
}

LAPILLI_TEST("scheduler: a failed recovery turns the option off and notifies") {
    Harness h;
    h.store.save_settings({true, "06:00", "Asia/Tokyo"});
    auto begun = h.store.begin_run("2026-10-04", "stuck", "t");
    (*begun)["checkpoint"] = Json{{"branch", "main"}, {"before", "a"}, {"after", "b"}, {"path", h.root.str() + "/Repo"},
                                  {"services", Json::array()}, {"running", Json::array()}, {"phase", "building"}};
    h.store.save_run(*begun);
    h.rollback_fails = true;
    auto scheduler = h.scheduler();
    scheduler.tick();
    LAPILLI_CHECK(!h.store.read_settings().enabled);
    LAPILLI_CHECK_EQ(joined(h.notified), std::string("git: exit 1"));
    const auto rows = h.database.all("SELECT status, payload FROM daily_update_runs WHERE id='stuck'");
    LAPILLI_CHECK(db::as_text(rows[0][0]) == std::string("failed"));
    const Json run = lapilli::json::parse(db::as_text(rows[0][1]).value_or(""));
    LAPILLI_CHECK_EQ(joined(statuses(run)), std::string("recovery-failed"));
    LAPILLI_CHECK_EQ(run["notification"], Json("noted"));
    LAPILLI_CHECK(run["checkpoint"].is_object());
}

LAPILLI_TEST("runtime: running, stop, start and healthy over the supervisor's hooks") {
    std::vector<std::string> calls;
    std::string ps_output;
    bool control_ok = true;
    dl::DailyRuntimeHooks hooks;
    hooks.catalog = [] { return Json::object(); };
    hooks.backend_running = [] { return true; };
    hooks.backend_start = [&calls] { calls.push_back("backend-start"); };
    hooks.backend_stop = [&calls] { calls.push_back("backend-stop"); };
    hooks.validate_managed = [](const std::string& code) { return code == "live"; };
    hooks.control = [&](const Json& service, const std::string& action, const std::string& actor) {
        calls.push_back(action + ":" + service["code"].get<std::string>() + ":" + actor);
        excubitor::supervisor::ControlResult result;
        result.ok = control_ok;
        return result;
    };
    hooks.command = [&](const std::string& program, const std::vector<std::string>& args, const std::string& cwd,
                        std::chrono::milliseconds, bool) {
        std::string line = program;
        for (const auto& arg : args) line += " " + arg;
        calls.push_back(line + " @" + cwd);
        return ps_output;
    };
    hooks.health.listening_ports = [](const Json&) { return std::vector<int>{8080}; };
    hooks.health.tcp_connect = [](int port, std::chrono::milliseconds) { return port == 9000; };
    hooks.process_cwd = "/ex";
    const auto runtime = dl::make_daily_runtime(hooks);

    const Json ex{{"code", "excubitor"}, {"runtime", "node"}};
    const Json live{{"code", "live"}, {"runtime", "node"}};
    const Json dead{{"code", "dead"}, {"runtime", "python"}};
    const Json compose{{"code", "db"}, {"runtime", "docker-compose"}, {"compose_file", "/c/dc.yml"}, {"services", Json::array({"pg"})}};
    const Json docker{{"code", "img"}, {"runtime", "docker"}};
    LAPILLI_CHECK(runtime.running(ex));
    LAPILLI_CHECK(runtime.running(live));
    LAPILLI_CHECK(!runtime.running(dead));
    LAPILLI_CHECK_EQ(throws([&] { runtime.running(docker); }), std::string("unsupported lifecycle: img"));
    ps_output = "";
    LAPILLI_CHECK(!runtime.running(compose));
    LAPILLI_CHECK_EQ(calls.back(), std::string("docker compose -f /c/dc.yml ps --all --format json pg @/ex"));
    ps_output = R"([{"State":"running"},{"State":"running"}])";
    LAPILLI_CHECK(runtime.running(compose));
    ps_output = "{\"State\":\"running\"}\n{\"State\":\"exited\"}";
    LAPILLI_CHECK_EQ(throws([&] { runtime.running(compose); }), std::string("mixed container state: db"));

    calls.clear();
    runtime.stop(ex);
    runtime.start(ex);
    runtime.start(live);
    ps_output = "";
    runtime.start(compose);
    LAPILLI_CHECK_EQ(joined(calls), std::string("backend-stop,backend-start,start:live:daily-update,restart:db:daily-update"));
    control_ok = false;
    LAPILLI_CHECK_EQ(throws([&] { runtime.start(live); }), std::string("start failed: live"));
    LAPILLI_CHECK_EQ(throws([&] { runtime.stop(live); }), std::string("stop failed: live"));
    runtime.stop(dead);  // a failed stop of something no longer running is fine

    LAPILLI_CHECK(runtime.healthy(ex));
    LAPILLI_CHECK(runtime.healthy(live));
    LAPILLI_CHECK(!runtime.healthy(dead));
    ps_output = R"([{"State":"running"}])";
    LAPILLI_CHECK(!runtime.healthy(Json{{"code", "db"}, {"runtime", "docker-compose"}, {"compose_file", "/c/dc.yml"}, {"port", 5432}}));
    LAPILLI_CHECK(runtime.healthy(Json{{"code", "db"}, {"runtime", "docker-compose"}, {"compose_file", "/c/dc.yml"}, {"port", 8080}}));
    LAPILLI_CHECK(runtime.healthy(Json{{"code", "db"}, {"runtime", "docker-compose"}, {"compose_file", "/c/dc.yml"}, {"port", 9000},
                                       {"health", Json{{"type", "tcp"}}}}));
    LAPILLI_CHECK(runtime.healthy(Json{{"code", "live"}, {"runtime", "node"}, {"port", 1}, {"health", Json{{"type", "http"}}}}) == false);
}

LAPILLI_TEST("health probe: http answers within the timeout") {
    dl::HealthProbeDeps deps;
    std::chrono::milliseconds timeout{0};
    deps.fetch = [&timeout](const lapilli::http::ClientRequest& request) {
        timeout = request.timeout;
        return response(request.url.find("ok") != std::string::npos ? 200 : 503);
    };
    LAPILLI_CHECK(dl::probe_service_health(Json{{"health", Json{{"type", "http"}, {"url", "http://127.0.0.1:1/ok"}}}}, deps));
    LAPILLI_CHECK_EQ(timeout.count(), 1000LL);
    LAPILLI_CHECK(!dl::probe_service_health(Json{{"health", Json{{"type", "http"}, {"url", "http://127.0.0.1:1/bad"}}}}, deps));
    LAPILLI_CHECK(!dl::probe_service_health(Json{{"health", Json{{"type", "http"}}}}, deps));
    deps.images = [] { return std::optional<std::vector<std::string>>(std::vector<std::string>{"Hora.exe"}); };
    LAPILLI_CHECK(dl::probe_service_health(Json{{"process_match", "hora.EXE"}, {"health", Json{{"type", "process"}}}}, deps));
    LAPILLI_CHECK(!dl::probe_service_health(Json{{"process_match", "other.exe"}, {"health", Json{{"type", "process"}}}}, deps));
}
