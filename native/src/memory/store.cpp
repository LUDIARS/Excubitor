// Domain: resource-monitoring
#include "memory/store.hpp"

#include <cmath>

namespace excubitor::memory {
namespace {

using lapilli::Json;

/** Whole numbers as integers, as the columns keep them. */
db::Value number(const std::optional<double>& value) {
    if (!value) return {};
    if (std::floor(*value) == *value && std::abs(*value) < 9e15) return static_cast<std::int64_t>(*value);
    return *value;
}
db::Value text(const std::optional<std::string>& value) { return value ? db::Value{*value} : db::Value{}; }

} // namespace

void insert_samples(db::SharedDatabase& database, const std::vector<Sample>& samples, long long now_ms) {
    database.transaction([&](db::Database& db) {
        for (const Sample& sample : samples) {
            db.run("INSERT INTO memory_samples (target_kind, target_key, service_instance_id, source, sampled_at, rss_bytes, heap_used_bytes, "
                   "heap_total_bytes, external_bytes, array_buffers_bytes, cpu_pct, pid, detail) "
                   "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13)",
                   {sample.kind, sample.key, text(sample.instance_id), sample.source, static_cast<std::int64_t>(now_ms), number(sample.rss_bytes),
                    number(sample.heap_used_bytes), number(sample.heap_total_bytes), number(sample.external_bytes), number(sample.array_buffers_bytes),
                    number(sample.cpu_pct), sample.pid ? db::Value{static_cast<std::int64_t>(*sample.pid)} : db::Value{},
                    sample.detail.is_null() ? db::Value{} : db::Value{lapilli::json::stringify(sample.detail)}});
        }
    });
}

void prune_samples(db::SharedDatabase& database, long long before_ms) {
    database.with([&](db::Database& db) { db.run("DELETE FROM memory_samples WHERE sampled_at < ?1", {static_cast<std::int64_t>(before_ms)}); });
}

Json query_series(db::SharedDatabase& database, const SeriesQuery& query) {
    std::string sql =
        "SELECT sampled_at AS t, rss_bytes AS rss, heap_used_bytes AS heap_used, heap_total_bytes AS heap_total, external_bytes AS external, "
        "array_buffers_bytes AS array_buffers, cpu_pct AS cpu FROM memory_samples WHERE target_kind = ?1 AND target_key = ?2 AND sampled_at >= ?3";
    std::vector<db::Value> values{query.kind, query.key, query.since_ms};
    if (query.source) {
        values.emplace_back(*query.source);
        sql += " AND source = ?" + std::to_string(values.size());
    }
    if (query.instance_id) {
        values.emplace_back(*query.instance_id);
        sql += " AND service_instance_id = ?" + std::to_string(values.size());
    }
    sql += " ORDER BY sampled_at ASC";
    return database.with([&](db::Database& db) { return db.objects(sql, values); });
}

std::vector<Point> points_of(const Json& series, const char* column) {
    std::vector<Point> points;
    for (const Json& row : series) {
        if (row[column].is_number()) points.push_back({row["t"].get<double>(), row[column].get<double>()});
    }
    return points;
}

Json latest_samples(db::SharedDatabase& database) {
    return database.with([](db::Database& db) {
        return db.objects(R"SQL(
            SELECT ms.target_kind, ms.target_key, ms.service_instance_id, si.started_at AS service_started_at,
                   ms.source, ms.sampled_at,
                   ms.rss_bytes, ms.heap_used_bytes, ms.heap_total_bytes, ms.external_bytes,
                   ms.array_buffers_bytes, ms.cpu_pct, ms.pid, ms.detail
            FROM memory_samples ms
            LEFT JOIN service_instances si ON si.id = ms.service_instance_id
            JOIN (
              SELECT target_kind, target_key, source, MAX(sampled_at) AS max_at
              FROM memory_samples
              GROUP BY target_kind, target_key, source
            ) latest
              ON latest.target_kind = ms.target_kind
             AND latest.target_key = ms.target_key
             AND latest.source = ms.source
             AND latest.max_at = ms.sampled_at
        )SQL");
    });
}

std::vector<std::string> wsl_targets(db::SharedDatabase& database, long long since_ms) {
    std::vector<std::string> keys;
    const auto rows = database.with([since_ms](db::Database& db) {
        return db.all("SELECT DISTINCT target_key FROM memory_samples WHERE target_kind = 'wsl' AND sampled_at >= ?1", {static_cast<std::int64_t>(since_ms)});
    });
    for (const auto& row : rows) keys.push_back(db::as_text(row[0]).value_or(""));
    return keys;
}

std::map<std::string, RunningInstance> running_instances(db::SharedDatabase& database) {
    const auto rows = database.with([](db::Database& db) {
        return db.all("SELECT s.code, si.id, si.pid, si.started_at FROM services s JOIN service_instances si ON si.service_id = s.id "
                      "WHERE s.is_active = 1 AND si.state = 'running'");
    });
    std::map<std::string, RunningInstance> running;
    for (const auto& row : rows) {
        RunningInstance instance{db::as_text(row[1]).value_or(""), std::nullopt, std::nullopt};
        if (const auto pid = db::as_integer(row[2])) instance.pid = *pid;
        if (const auto started = db::as_integer(row[3])) instance.started_at = *started;
        running[db::as_text(row[0]).value_or("")] = std::move(instance);
    }
    return running;
}

bool raise_task(db::SharedDatabase& database, const std::optional<std::string>& instance_id, const std::string& prefix, const std::string& summary,
                const std::string& new_id) {
    bool made = false;
    database.transaction([&](db::Database& db) {
        const auto open = db.all(
            "UPDATE error_tasks SET occurrence_count = occurrence_count + 1, summary = ?1, last_seen_at = unixepoch() * 1000, updated_at = unixepoch() * 1000 "
            "WHERE state IN ('open', 'ack', 'snoozed') AND summary LIKE ?2 AND service_instance_id IS ?3 RETURNING id",
            {summary, prefix + "%", text(instance_id)});
        if (!open.empty()) return;
        db.run("INSERT INTO error_tasks (id, service_instance_id, severity, summary, first_seen_at, last_seen_at) "
               "VALUES (?1, ?2, 'warn', ?3, unixepoch() * 1000, unixepoch() * 1000)",
               {new_id, text(instance_id), summary});
        made = true;
    });
    return made;
}

} // namespace excubitor::memory
