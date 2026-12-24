// Domain: update
#include "daily/daily_store.hpp"
#include "common/number_text.hpp"

#include <cstdio>
#include <stdexcept>

namespace excubitor::daily {

bool valid_daily_time(const std::string& text) {
    // ^(?:[01]\d|2[0-3]):[0-5]\d$
    if (text.size() != 5 || text[2] != ':') return false;
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    if (!digit(text[0]) || !digit(text[1]) || !digit(text[3]) || !digit(text[4])) return false;
    const int hour = (text[0] - '0') * 10 + (text[1] - '0');
    return hour <= 23 && text[3] <= '5';
}

bool valid_timezone(const std::string& name) {
    try {
        (void)std::chrono::locate_zone(name);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

DailySettings parse_daily_settings(const Json& value) {
    if (!value.is_object()) throw std::invalid_argument("daily update settings: expected an object");
    for (const auto& item : value.items()) {
        if (item.key() != "enabled" && item.key() != "time" && item.key() != "timezone") {
            throw std::invalid_argument("daily update settings: unrecognized key " + item.key());
        }
    }
    const auto enabled = value.find("enabled");
    const auto time = value.find("time");
    const auto timezone = value.find("timezone");
    if (enabled == value.end() || !enabled->is_boolean()) throw std::invalid_argument("daily update settings: enabled");
    if (time == value.end() || !time->is_string() || !valid_daily_time(time->get<std::string>())) {
        throw std::invalid_argument("daily update settings: time");
    }
    if (timezone == value.end() || !timezone->is_string()) throw std::invalid_argument("daily update settings: timezone");
    const auto zone = timezone->get<std::string>();
    if (zone.empty() || zone.size() > 100 || !valid_timezone(zone)) throw std::invalid_argument("Invalid IANA timezone");
    return {enabled->get<bool>(), time->get<std::string>(), zone};
}

Json daily_settings_json(const DailySettings& settings) {
    Json out = Json::object();
    out["enabled"] = settings.enabled;
    out["time"] = settings.time;
    out["timezone"] = settings.timezone;
    return out;
}

std::string default_timezone() {
    try {
        // Intl gives every spelling of UTC as "UTC".
        const std::string name(std::chrono::current_zone()->name());
        for (const char* utc : {"Etc/UTC", "Etc/UCT", "Etc/Universal", "Etc/Zulu", "Etc/GMT", "UCT", "Universal", "Zulu", "GMT"}) {
            if (name == utc) return "UTC";
        }
        return name;
    } catch (const std::exception&) {
        return "UTC";
    }
}

std::optional<std::string> due_daily_date(const DailySettings& settings, std::chrono::system_clock::time_point now) {
    if (!settings.enabled) return std::nullopt;
    const auto* zone = std::chrono::locate_zone(settings.timezone);
    const auto local = zone->to_local(std::chrono::floor<std::chrono::minutes>(now));
    const auto day = std::chrono::floor<std::chrono::days>(local);
    const std::chrono::year_month_day ymd{day};
    const long long minute = std::chrono::duration_cast<std::chrono::minutes>(local - day).count();
    const int hour = require_integer<int>(settings.time.substr(0, 2));
    const int min = require_integer<int>(settings.time.substr(3, 2));
    const long long scheduled = hour * 60LL + min;
    if (minute < scheduled || minute >= scheduled + 60) return std::nullopt;
    char text[16];
    std::snprintf(text, sizeof(text), "%04d-%02u-%02u", static_cast<int>(ymd.year()), static_cast<unsigned>(ymd.month()),
                  static_cast<unsigned>(ymd.day()));
    return std::string(text);
}

Json new_daily_run(const std::string& id, const std::string& day, const std::string& started_at) {
    Json run = Json::object();
    run["id"] = id;
    run["day"] = day;
    run["startedAt"] = started_at;
    run["finishedAt"] = nullptr;
    run["status"] = "running";
    run["checkpoint"] = nullptr;
    run["events"] = Json::array();
    run["notification"] = nullptr;
    return run;
}

void add_daily_event(Json& run, const std::string& repository, const std::string& status, const std::string& detail) {
    Json event = Json::object();
    event["repository"] = repository;
    event["status"] = status;
    event["detail"] = detail;
    run["events"].push_back(std::move(event));
}

DailySettings DailyStore::read_settings() {
    const auto rows = database_.all("SELECT settings FROM daily_update_state WHERE id=1");
    if (rows.empty()) return {false, "06:00", default_timezone()};
    return parse_daily_settings(lapilli::json::parse(db::as_text(rows[0][0]).value_or("")));
}

void DailyStore::save_settings(const DailySettings& settings) {
    database_.run("INSERT INTO daily_update_state(id,settings) VALUES(1,?) ON CONFLICT(id) DO UPDATE SET settings=excluded.settings",
                  {lapilli::json::stringify(daily_settings_json(settings))});
}

std::optional<Json> DailyStore::active_run() {
    const auto rows = database_.all("SELECT payload FROM daily_update_runs WHERE status='running' LIMIT 1");
    if (rows.empty()) return std::nullopt;
    return lapilli::json::parse(db::as_text(rows[0][0]).value_or(""));
}

void DailyStore::save_run(const Json& run) {
    database_.run("UPDATE daily_update_runs SET status=?,payload=? WHERE id=?",
                  {run.at("status").get<std::string>(), lapilli::json::stringify(run), run.at("id").get<std::string>()});
}

namespace {

/** work() in one BEGIN IMMEDIATE transaction. */
template <typename Work>
auto immediate(db::Database& database, Work&& work) {
    database.exec("BEGIN IMMEDIATE");
    try {
        auto result = work();
        database.exec("COMMIT");
        return result;
    } catch (...) {
        try {
            database.exec("ROLLBACK");
        } catch (...) {
        }
        throw;
    }
}

} // namespace

bool DailyStore::exists(const std::string& sql, const std::vector<db::Value>& params) { return !database_.all(sql, params).empty(); }

std::optional<Json> DailyStore::begin_run(const std::string& day, const std::string& id, const std::string& started_at) {
    return immediate(database_, [&]() -> std::optional<Json> {
        if (exists("SELECT 1 FROM daily_update_runs WHERE status='running' LIMIT 1") ||
            exists("SELECT 1 FROM federation_operations WHERE status IN ('running','restarting','queued') LIMIT 1") ||
            exists("SELECT 1 FROM daily_manual_updates LIMIT 1") || exists("SELECT 1 FROM daily_update_runs WHERE day=?", {day})) {
            return std::nullopt;
        }
        Json run = new_daily_run(id, day, started_at);
        database_.run("INSERT INTO daily_update_runs(id,day,started_at,status,payload) VALUES(?,?,?,?,?)",
                      {id, day, started_at, std::string("running"), lapilli::json::stringify(run)});
        return run;
    });
}

std::vector<Json> DailyStore::runs() {
    std::vector<Json> out;
    for (const auto& row : database_.all("SELECT payload FROM daily_update_runs ORDER BY started_at DESC LIMIT 30")) {
        out.push_back(lapilli::json::parse(db::as_text(row[0]).value_or("")));
    }
    return out;
}

bool DailyStore::begin_manual_update(const std::string& id) {
    return immediate(database_, [&] {
        if (exists("SELECT 1 FROM daily_update_runs WHERE status='running' LIMIT 1")) return false;
        database_.run("INSERT INTO daily_manual_updates(id) VALUES(?)", {id});
        return true;
    });
}

void DailyStore::end_manual_update(const std::string& id) { database_.run("DELETE FROM daily_manual_updates WHERE id=?", {id}); }

bool DailyStore::retry_recovery(const std::string& id) {
    return immediate(database_, [&] {
        if (exists("SELECT 1 FROM daily_update_runs WHERE status='running' LIMIT 1") || exists("SELECT 1 FROM daily_manual_updates LIMIT 1") ||
            exists("SELECT 1 FROM federation_operations WHERE status IN ('running','restarting','queued') LIMIT 1")) {
            return false;
        }
        const auto rows = database_.all("SELECT payload FROM daily_update_runs WHERE id=? AND status='failed'", {id});
        if (rows.empty()) return false;
        Json run = lapilli::json::parse(db::as_text(rows[0][0]).value_or(""));
        if (!run.contains("checkpoint") || run["checkpoint"].is_null()) return false;
        run["status"] = "running";
        run["finishedAt"] = nullptr;
        save_run(run);
        return true;
    });
}

void DailyStore::clear_manual_updates() { database_.run("DELETE FROM daily_manual_updates"); }

} // namespace excubitor::daily
