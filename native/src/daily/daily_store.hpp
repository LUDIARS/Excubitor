// Domain: update
// The daily update's settings and runs (src/update/daily/types.ts, schedule.ts, store.ts).
//   - settings: {"enabled", "time" (HH:MM), "timezone" (IANA)} in daily_update_state, per site;
//     the default is disabled at 06:00 in this machine's zone.
//   - dueDailyDate: the local date (YYYY-MM-DD in the settings' zone) while the local time is in
//     the hour after the configured time; a date key, not 24 elapsed hours, so neither DST nor a
//     restart runs a day twice.
//   - a run is the JSON document Node stores (id, day, startedAt, finishedAt, status, checkpoint,
//     events, notification), kept as JSON here so both sides read each other's rows.
//   - beginDailyRun is one IMMEDIATE transaction: nothing running, no federation operation, no
//     manual update and no run for that day yet.
#pragma once
#include "db/sqlite.hpp"
#include <lapilli/json.hpp>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::daily {

using lapilli::Json;

struct DailySettings {
    bool enabled = false;
    std::string time = "06:00";
    std::string timezone;
};

/** ^(?:[01]\d|2[0-3]):[0-5]\d$ */
bool valid_daily_time(const std::string& text);
/** An IANA zone this machine knows. */
bool valid_timezone(const std::string& name);

/** DailySettingsSchema.parse (strict). Throws std::invalid_argument. */
DailySettings parse_daily_settings(const Json& value);
Json daily_settings_json(const DailySettings& settings);

/** Intl.DateTimeFormat().resolvedOptions().timeZone. */
std::string default_timezone();

/** dueDailyDate. */
std::optional<std::string> due_daily_date(const DailySettings& settings, std::chrono::system_clock::time_point now);

/** A new run document. */
Json new_daily_run(const std::string& id, const std::string& day, const std::string& started_at);

/** Appends {"repository", "status", "detail"} to run.events. */
void add_daily_event(Json& run, const std::string& repository, const std::string& status, const std::string& detail);

class DailyStore {
public:
    explicit DailyStore(db::Database& database) : database_(database) {}

    DailySettings read_settings();
    void save_settings(const DailySettings& settings);
    std::optional<Json> active_run();
    void save_run(const Json& run);
    /** beginDailyRun; nullopt when another update holds the slot or the day already ran. */
    std::optional<Json> begin_run(const std::string& day, const std::string& id, const std::string& started_at);
    /** clearInterruptedManualUpdates (supervisor boot only). */
    void clear_manual_updates();
    /** dailyRuns: the last 30, newest first. */
    std::vector<Json> runs();
    /** beginManualUpdate: false while a daily run is going. */
    bool begin_manual_update(const std::string& id);
    void end_manual_update(const std::string& id);
    /** retryDailyRecovery: puts a failed run with a checkpoint back to running (the supervisor picks it up). */
    bool retry_recovery(const std::string& id);

private:
    bool exists(const std::string& sql, const std::vector<db::Value>& params = {});

    db::Database& database_;
};

} // namespace excubitor::daily
