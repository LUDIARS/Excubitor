// Domain: persistence
// Stage 5a-1: the database excubitor-backend.exe prepares before Node starts. Every table Node
// creates (db/excubitor_schema), the schema waiting for another writer instead of failing (BEGIN
// IMMEDIATE), the liveness_history retention sweep and its loop.
#include "lapilli/test/check.hpp"

#include "backend/retention_loop.hpp"
#include "db/excubitor_schema.hpp"
#include "db/retention.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace db = excubitor::db;
namespace be = excubitor::backend;
using lapilli::Json;

namespace {

std::set<std::string> names_of(db::Database& database, const std::string& type) {
    std::set<std::string> out;
    for (const auto& row : database.all("SELECT name FROM sqlite_master WHERE type = ?1", {db::Value{type}})) {
        out.insert(*db::as_text(row[0]));
    }
    return out;
}

bool has_column(db::Database& database, const std::string& table, const std::string& column) {
    for (const auto& row : database.all("PRAGMA table_info(" + table + ")")) {
        if (db::as_text(row[1]) == column) return true;
    }
    return false;
}

std::string temp_db(const std::string& name) {
    const auto dir = std::filesystem::temp_directory_path() / ("excubitor-backend-db-" + name + "-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    return lapilli::fs::to_utf8(dir / "excubitor.sqlite");
}

} // namespace

LAPILLI_TEST("schema: every table Node creates, idempotent, with the later columns") {
    db::Database database(":memory:", true);
    db::ensure_excubitor_schema(database);
    db::ensure_excubitor_schema(database);
    const auto tables = names_of(database, "table");
    for (const char* name : {"hosts", "services", "service_instances", "service_instance_logs", "liveness_history",
                             "health_alert_state", "error_rules", "error_tasks", "auto_fix_runs", "audit_log",
                             "memory_samples", "launch_profile", "service_prefs", "service_deployments", "remote_peers",
                             "mesh_request_nonces", "federation_coverage_prefs", "federation_operations",
                             "aws_compute_identity", "aws_compute_targets", "aws_compute_jobs", "daily_update_state",
                             "daily_update_runs", "daily_manual_updates", "colab_site_jobs", "deploy_notices"}) {
        LAPILLI_CHECK(tables.count(name) == 1);
    }
    const auto indexes = names_of(database, "index");
    for (const char* name : {"idx_memory_samples_target", "idx_aws_compute_active_target", "idx_daily_update_active",
                             "colab_site_single_active", "mesh_request_nonces_expiry"}) {
        LAPILLI_CHECK(indexes.count(name) == 1);
    }
    LAPILLI_CHECK(has_column(database, "memory_samples", "cpu_pct"));
    LAPILLI_CHECK(has_column(database, "remote_peers", "cf_access_secret"));
    LAPILLI_CHECK(has_column(database, "service_prefs", "autostart"));
    LAPILLI_CHECK_EQ(database.all("SELECT id FROM launch_profile").size(), std::size_t{1});
}

LAPILLI_TEST("schema: an older database gets the added columns") {
    db::Database database(":memory:", true);
    database.exec("CREATE TABLE memory_samples (id INTEGER PRIMARY KEY AUTOINCREMENT, target_kind TEXT NOT NULL, target_key TEXT NOT NULL, service_instance_id TEXT, source TEXT NOT NULL, sampled_at INTEGER NOT NULL)");
    db::ensure_excubitor_schema(database);
    LAPILLI_CHECK(has_column(database, "memory_samples", "cpu_pct"));
}

LAPILLI_TEST("schema: waits for another writer instead of failing with database is locked") {
    const auto path = temp_db("lock");
    db::Database first(path, true);
    db::ensure_excubitor_schema(first);
    // A reader that later wants to write is what failed at once before (deferred BEGIN).
    first.exec("BEGIN IMMEDIATE");
    first.run("INSERT INTO audit_log (action) VALUES ('held')");
    std::thread release([&first] {
        std::this_thread::sleep_for(std::chrono::milliseconds(400));
        first.exec("COMMIT");
    });
    db::Database second(path);
    const auto started = std::chrono::steady_clock::now();
    db::ensure_excubitor_schema(second);
    release.join();
    LAPILLI_CHECK(std::chrono::steady_clock::now() - started >= std::chrono::milliseconds(300));
    LAPILLI_CHECK_EQ(second.all("SELECT id FROM audit_log").size(), std::size_t{1});
}

LAPILLI_TEST("retention: settings from the catalog, defaults and the minute floor") {
    const auto defaults = db::retention_config_of(Json::object());
    LAPILLI_CHECK(defaults.enabled);
    LAPILLI_CHECK_EQ(defaults.batch_rows, std::int64_t{50000});
    LAPILLI_CHECK_EQ(db::retention_interval_ms(defaults), std::int64_t{3'600'000});
    const auto read = db::retention_config_of(lapilli::json::parse(
        R"({"retention":{"enabled":false,"liveness_hours":2,"interval_min":0.5,"batch_rows":7}})"));
    LAPILLI_CHECK(!read.enabled);
    LAPILLI_CHECK_EQ(read.batch_rows, std::int64_t{7});
    LAPILLI_CHECK_EQ(db::retention_interval_ms(read), std::int64_t{60'000});
}

LAPILLI_TEST("retention: deletes rows older than liveness_hours in batches and keeps the rest") {
    db::Database database(":memory:", true);
    db::ensure_excubitor_schema(database);
    database.exec("PRAGMA foreign_keys = OFF");
    const std::int64_t now = 10'000'000'000;
    for (int i = 0; i < 5; ++i) {
        database.run("INSERT INTO liveness_history (service_instance_id, probed_at, ok) VALUES ('i', ?1, 1)",
                     {db::Value{now - 3 * 3'600'000 - i}});
    }
    database.run("INSERT INTO liveness_history (service_instance_id, probed_at, ok) VALUES ('i', ?1, 1)",
                 {db::Value{now - 3'600'000}});
    db::RetentionConfig config;
    config.liveness_hours = 2;
    config.batch_rows = 2;
    LAPILLI_CHECK_EQ(db::sweep_retention_once(database, config, now), std::int64_t{5});
    LAPILLI_CHECK_EQ(database.all("SELECT id FROM liveness_history").size(), std::size_t{1});
    LAPILLI_CHECK_EQ(db::sweep_retention_once(database, config, now), std::int64_t{0});
}

LAPILLI_TEST("retention loop: sweeps while enabled and keeps the last good settings when the catalog fails") {
    int loads = 0;
    std::vector<std::int64_t> swept;
    std::vector<std::string> warnings;
    be::RetentionLoop loop({
        [&loads]() -> db::RetentionConfig {
            if (++loads == 2) throw std::runtime_error("catalog broken");
            db::RetentionConfig config;
            config.interval_min = loads == 1 ? 5 : 10;
            config.batch_rows = loads;
            return config;
        },
        [&swept](const db::RetentionConfig& config) -> std::int64_t {
            swept.push_back(config.batch_rows);
            return 0;
        },
        [&warnings](int level, const std::string& message, const std::string&) {
            if (level >= 40) warnings.push_back(message);
        },
    });
    LAPILLI_CHECK_EQ(loop.tick(), std::int64_t{300'000});
    LAPILLI_CHECK_EQ(loop.tick(), std::int64_t{300'000});
    LAPILLI_CHECK_EQ(warnings.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(loop.tick(), std::int64_t{600'000});
    LAPILLI_CHECK(swept == (std::vector<std::int64_t>{1, 1, 3}));

    be::RetentionLoop disabled({
        [] { db::RetentionConfig config; config.enabled = false; return config; },
        [](const db::RetentionConfig&) -> std::int64_t { throw std::logic_error("must not sweep"); },
        [](int, const std::string&, const std::string&) {},
    });
    LAPILLI_CHECK_EQ(disabled.tick(), std::int64_t{3'600'000});
}

LAPILLI_TEST("retention loop: start sweeps at once and stop returns without waiting for the interval") {
    std::atomic<int> sweeps{0};
    be::RetentionLoop loop({
        [] { return db::RetentionConfig{}; },
        [&sweeps](const db::RetentionConfig&) -> std::int64_t { ++sweeps; return 0; },
        [](int, const std::string&, const std::string&) {},
    });
    loop.start();
    for (int i = 0; i < 100 && sweeps.load() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto started = std::chrono::steady_clock::now();
    loop.stop();
    LAPILLI_CHECK_EQ(sweeps.load(), 1);
    LAPILLI_CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(5));
}
