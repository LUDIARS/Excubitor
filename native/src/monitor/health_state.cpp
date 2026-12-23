#include "monitor/health_state.hpp"

#include "common/json_fields.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <cstdio>
#include <ctime>

namespace excubitor::monitor {
namespace {

using lapilli::Json;

constexpr long long kRetryIntervalMs = 30000;
/** Fewer than this many at once are ordinary outages. */
constexpr std::size_t kMassDropCount = 5;

/** ensure one service_instances row (state pending) for the service. */
void ensure_instance(db::Database& database, const std::string& code, long long now_ms) {
    database.run(R"SQL(
        INSERT INTO service_instances (id, service_id, state, created_at, updated_at)
        SELECT lower(hex(randomblob(16))), s.id, 'pending', ?2, ?2
        FROM services s
        WHERE s.code = ?1
          AND NOT EXISTS (SELECT 1 FROM service_instances si WHERE si.service_id = s.id)
    )SQL", {code, now_ms});
}

/** markServiceHealth: true when the state changed since the last history row. */
bool write_one(db::Database& database, const std::string& code, const ServiceHealth& result, long long now_ms, long long heartbeat_ms) {
    ensure_instance(database, code, now_ms);
    database.run(R"SQL(
        UPDATE service_instances
        SET state = ?2,
            last_seen_at = CASE WHEN ?3 = 1 THEN ?4 ELSE last_seen_at END,
            reported_version = ?5,
            updated_at = ?4
        WHERE service_id IN (SELECT id FROM services WHERE code = ?1)
    )SQL", {code, std::string(result.ok ? "running" : "stopped"), std::int64_t{result.ok ? 1 : 0}, now_ms,
            result.reported_version ? db::Value(*result.reported_version) : db::Value(std::monostate{})});
    const auto instance = database.all(R"SQL(
        SELECT si.id FROM service_instances si JOIN services s ON s.id = si.service_id WHERE s.code = ?1 LIMIT 1
    )SQL", {code});
    if (instance.empty()) return false;
    const std::string id = db::as_text(instance[0][0]).value_or("");
    const auto latest = database.all(R"SQL(
        SELECT ok, probed_at FROM liveness_history WHERE service_instance_id = ?1 ORDER BY probed_at DESC, id DESC LIMIT 1
    )SQL", {id});
    const bool known = !latest.empty();
    const bool was_ok = known && db::as_integer(latest[0][0]).value_or(0) == 1;
    const long long probed_at = known ? db::as_integer(latest[0][1]).value_or(0) : 0;
    const bool changed = known && was_ok != result.ok;
    // shouldRecordLiveness: a first row, a change, or a heartbeat.
    if (known && !changed && now_ms - probed_at < heartbeat_ms) return false;
    Json detail = Json::object();
    detail["source"] = "health";
    detail["reason"] = result.reason;
    detail["detail"] = fields::or_null(result.detail);
    database.run("INSERT INTO liveness_history (service_instance_id, probed_at, ok, detail) VALUES (?1, ?2, ?3, ?4)",
                 {id, now_ms, std::int64_t{result.ok ? 1 : 0}, lapilli::json::stringify(detail)});
    return changed;
}

struct AlertState {
    std::optional<long long> down_since;
    std::optional<long long> notified_at;
    std::optional<long long> last_attempt_at;
};

std::optional<AlertState> read_state(db::SharedDatabase& database, const std::string& code) {
    const auto rows = database.with([&](db::Database& db) {
        return db.all("SELECT down_since, notified_at, last_attempt_at FROM health_alert_state WHERE service_code = ?1", {code});
    });
    if (rows.empty()) return std::nullopt;
    const auto time = [&](std::size_t i) -> std::optional<long long> {
        const auto value = db::as_integer(rows[0][i]);
        return value && *value != 0 ? std::optional<long long>(*value) : std::nullopt;
    };
    return AlertState{time(0), time(1), time(2)};
}

void run(db::SharedDatabase& database, const std::string& sql, const std::vector<db::Value>& params) {
    database.with([&](db::Database& db) { db.run(sql, params); });
}

void clear_incident(db::SharedDatabase& database, const std::string& code, long long now_ms) {
    run(database, R"SQL(
        UPDATE health_alert_state
        SET down_since = NULL, notified_at = NULL, last_attempt_at = NULL, last_error = NULL, last_probe_at = ?2, updated_at = ?2
        WHERE service_code = ?1
    )SQL", {code, now_ms});
}

void mark_attempt(db::SharedDatabase& database, const std::string& code, long long now_ms) {
    run(database, "UPDATE health_alert_state SET last_attempt_at = ?2, updated_at = ?2 WHERE service_code = ?1", {code, now_ms});
}

void record_failure(db::SharedDatabase& database, const std::string& code, long long now_ms, const std::string& error, const AlertDeps& deps) {
    run(database, "UPDATE health_alert_state SET last_error = ?2, updated_at = ?3 WHERE service_code = ?1", {code, error, now_ms});
    deps.log(40, "downtime notification failed", Json{{"code", code}, {"err", error}});
}

struct Observation {
    std::string code;
    std::string name;
    const ServiceHealth* health;
    /** watch.always_on is not false. */
    bool told;
};

void process_recovery(db::SharedDatabase& database, const Observation& seen, long long now_ms,
                      const std::optional<daily::DiscordConfig>& config, const AlertDeps& deps) {
    const auto state = read_state(database, seen.code);
    if (!state || !state->down_since) return;
    if (!state->notified_at || !config || !config->enabled || !config->notify_recovery) return clear_incident(database, seen.code, now_ms);
    if (state->last_attempt_at && now_ms - *state->last_attempt_at < kRetryIntervalMs) return;
    mark_attempt(database, seen.code, now_ms);
    try {
        deps.send(config->webhook_url, "✅ **Service recovered: " + seen.name + " (" + seen.code + ")**\nDowntime: " +
                                           format_duration(now_ms - *state->down_since) + ".\nHealthy at " + iso_time(now_ms) + ".");
        clear_incident(database, seen.code, now_ms);
        deps.log(30, "recovery alert sent", Json{{"code", seen.code}});
    } catch (const std::exception& error) {
        record_failure(database, seen.code, now_ms, error.what(), deps);
    }
}

} // namespace

std::string iso_time(long long ms) {
    std::time_t seconds = static_cast<std::time_t>(ms / 1000);
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts, &seconds);
#else
    gmtime_r(&seconds, &parts);
#endif
    char text[40];
    std::snprintf(text, sizeof text, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday,
                  parts.tm_hour, parts.tm_min, parts.tm_sec, static_cast<int>(ms % 1000));
    return text;
}

std::string format_duration(long long ms) {
    const long long total = std::max(0LL, ms / 1000);
    const long long hours = total / 3600;
    const long long minutes = total % 3600 / 60;
    if (hours > 0) return std::to_string(hours) + "h " + std::to_string(minutes) + "m";
    if (minutes > 0) return std::to_string(minutes) + "m " + std::to_string(total % 60) + "s";
    return std::to_string(total) + "s";
}

void write_host_scan(db::SharedDatabase& database, const Json& services, const std::set<std::string>& images) {
    database.transaction([&](db::Database& db) {
        for (const Json& service : services) {
            const std::string match = fields::text_or_empty(service, "process_match");
            if (match.empty()) continue;
            const std::string code = fields::text_or_empty(service, "code");
            const bool alive = images.count(lapilli::text::ascii_lower(match)) > 0;
            db.run(R"SQL(
                INSERT INTO service_instances (id, service_id, state, created_at, updated_at)
                SELECT lower(hex(randomblob(16))), s.id, 'pending', unixepoch() * 1000, unixepoch() * 1000
                FROM services s
                WHERE s.code = ?1
                  AND NOT EXISTS (SELECT 1 FROM service_instances si WHERE si.service_id = s.id)
            )SQL", {code});
            db.run(R"SQL(
                UPDATE service_instances
                SET state = ?2,
                    last_seen_at = CASE WHEN ?2 = 'running' THEN unixepoch() * 1000 ELSE last_seen_at END,
                    updated_at = unixepoch() * 1000
                WHERE service_id IN (SELECT id FROM services WHERE code = ?1)
            )SQL", {code, std::string(alive ? "running" : "stopped")});
        }
    });
}

std::vector<HealthChange> write_health_states(db::SharedDatabase& database, const Json& services, const HealthResults& results,
                                              long long now_ms, long long heartbeat_ms) {
    std::vector<HealthChange> changes;
    database.transaction([&](db::Database& db) {
        for (const Json& service : services) {
            const std::string code = fields::text_or_empty(service, "code");
            const auto result = results.find(code);
            if (result == results.end() || result->second.reason == "not_configured") continue;
            if (write_one(db, code, result->second, now_ms, heartbeat_ms)) changes.push_back({code, result->second.ok});
        }
    });
    return changes;
}

std::map<std::string, long long> recorded_pids(db::SharedDatabase& database, const std::vector<std::string>& codes) {
    std::map<std::string, long long> pids;
    database.with([&](db::Database& db) {
        for (const std::string& code : codes) {
            const auto rows = db.all(R"SQL(
                SELECT si.pid FROM service_instances si JOIN services s ON s.id = si.service_id
                WHERE s.code = ?1 AND si.pid IS NOT NULL AND si.state IN ('running', 'pending') LIMIT 1
            )SQL", {code});
            if (!rows.empty()) pids[code] = db::as_integer(rows[0][0]).value_or(0);
        }
    });
    return pids;
}

std::set<std::string> last_seen_up(db::SharedDatabase& database) {
    std::set<std::string> up;
    const auto rows = database.with([](db::Database& db) {
        return db.all(R"SQL(
            SELECT s.code FROM services s
            JOIN service_instances si ON si.service_id = s.id
            JOIN liveness_history lh ON lh.id = (
                SELECT lh2.id FROM liveness_history lh2 WHERE lh2.service_instance_id = si.id ORDER BY lh2.probed_at DESC, lh2.id DESC LIMIT 1
            )
            WHERE s.is_active = 1 AND lh.ok = 1
        )SQL");
    });
    for (const auto& row : rows) up.insert(db::as_text(row[0]).value_or(""));
    return up;
}

std::vector<std::string> mass_drop(const std::set<std::string>& up_before, const HealthResults& results) {
    std::vector<std::string> dropped;
    for (const std::string& code : up_before) {
        const auto result = results.find(code);
        if (result != results.end() && !result->second.ok && result->second.reason != "not_configured") dropped.push_back(code);
    }
    if (dropped.size() < kMassDropCount || dropped.size() * 2 < up_before.size()) dropped.clear();
    return dropped;
}

void process_downtime_alerts(db::SharedDatabase& database, const Json& services, const HealthResults& results, long long now_ms,
                             const AlertDeps& deps) {
    std::vector<Observation> observations;
    for (const Json& service : services) {
        const std::string code = fields::text_or_empty(service, "code");
        const auto result = results.find(code);
        if (result == results.end() || result->second.reason == "not_configured") continue;
        const Json* watch = fields::member(service, "watch");
        const bool told = watch == nullptr || fields::boolean(*watch, "always_on").value_or(true);
        observations.push_back({code, fields::text_or_empty(service, "name"), &result->second, told});
    }
    // recordFailedProbes: down_since keeps the first failure.
    database.transaction([&](db::Database& db) {
        for (const Observation& seen : observations) {
            if (seen.health->ok) continue;
            db.run(R"SQL(
                INSERT INTO health_alert_state (service_code, down_since, last_probe_at, updated_at)
                VALUES (?1, ?2, ?2, ?2)
                ON CONFLICT(service_code) DO UPDATE SET
                  down_since = COALESCE(health_alert_state.down_since, excluded.down_since),
                  last_probe_at = excluded.last_probe_at,
                  updated_at = excluded.updated_at
            )SQL", {seen.code, now_ms});
        }
    });

    const auto config = deps.config();
    struct Due {
        const Observation* seen;
        long long down_since;
    };
    std::map<long long, std::vector<Due>> due;
    for (const Observation& seen : observations) {
        if (seen.health->ok) {
            process_recovery(database, seen, now_ms, config, deps);
            continue;
        }
        const auto state = read_state(database, seen.code);
        if (!state || !state->down_since || state->notified_at || !seen.told) continue;
        if (now_ms - *state->down_since < (config ? config->downtime_threshold_sec : 60) * 1000) continue;
        if (!config || !config->enabled) continue;
        if (state->last_attempt_at && now_ms - *state->last_attempt_at < kRetryIntervalMs) continue;
        due[*state->down_since].push_back({&seen, *state->down_since});
    }
    for (auto& [down_since, group] : due) {
        // Many that went down in the same round are one event, told once.
        const bool together = group.size() >= kMassDropCount;
        std::vector<std::vector<Due>> messages;
        if (together) messages.push_back(group);
        else {
            for (const Due& one : group) messages.push_back({one});
        }
        for (const auto& message : messages) {
            std::string text;
            const std::string since = "Down for " + format_duration(now_ms - down_since) + " (since " + iso_time(down_since) + ").";
            if (together) {
                text = "🚨 **" + std::to_string(message.size()) + " services went down in the same check**\n" + since +
                       "\nOne cause is likely (this PC, its network or the watcher itself).\n";
                std::string names;
                for (const Due& one : message) names += (names.empty() ? "" : ", ") + one.seen->code;
                text += names;
            } else {
                const Observation& seen = *message.front().seen;
                text = "🚨 **Service down: " + seen.name + " (" + seen.code + ")**\n" + since + "\nHealth: " + seen.health->reason +
                       (seen.health->detail && !seen.health->detail->empty() ? " — " + *seen.health->detail : "");
            }
            for (const Due& one : message) mark_attempt(database, one.seen->code, now_ms);
            try {
                deps.send(config->webhook_url, text);
                for (const Due& one : message) {
                    run(database, "UPDATE health_alert_state SET notified_at = ?2, last_error = NULL, updated_at = ?2 WHERE service_code = ?1",
                        {one.seen->code, now_ms});
                    deps.log(40, "downtime alert sent", Json{{"code", one.seen->code}, {"downSince", down_since}, {"together", message.size()}});
                }
            } catch (const std::exception& error) {
                for (const Due& one : message) record_failure(database, one.seen->code, now_ms, error.what(), deps);
            }
        }
    }
}

} // namespace excubitor::monitor
