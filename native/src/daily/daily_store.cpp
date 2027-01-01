// Domain: update
#include "daily/daily_store.hpp"

#include <cstdio>
#include <lapilli/text.hpp>
#include <stdexcept>
#include <string_view>

namespace excubitor::daily {
namespace {

bool valid_time(const std::string& text) {
    // ^(?:[01]\d|2[0-3]):[0-5]\d$
    if (text.size() != 5 || text[2] != ':') return false;
    const auto digit = [](char c) { return c >= '0' && c <= '9'; };
    if (!digit(text[0]) || !digit(text[1]) || !digit(text[3]) || !digit(text[4])) return false;
    const int hour = (text[0] - '0') * 10 + (text[1] - '0');
    return hour <= 23 && text[3] <= '5';
}

// Intl offset identifiers are signed HH, HHMM or HH:MM. Keep the original
// spelling in settings, including negative zero and U+2212.
std::optional<std::chrono::minutes> fixed_offset(std::string_view text) {
    constexpr std::string_view minus = "\xE2\x88\x92";
    const bool negative = text.starts_with('-') || text.starts_with(minus);
    if (!negative && !text.starts_with('+')) return std::nullopt;
    text.remove_prefix(text.starts_with(minus) ? minus.size() : 1);
    if (text.size() != 2 && text.size() != 4 && !(text.size() == 5 && text[2] == ':'))
        return std::nullopt;
    const auto pair = [](std::string_view digits) {
        if (digits.find_first_not_of("0123456789") != std::string_view::npos) return -1;
        return (digits[0] - '0') * 10 + digits[1] - '0';
    };
    const int hours = pair(text.substr(0, 2));
    const int minutes = text.size() == 2 ? 0 : pair(text.substr(text.size() - 2));
    if (hours < 0 || hours > 23 || minutes < 0 || minutes > 59) return std::nullopt;
    return std::chrono::minutes{(negative ? -1 : 1) * (hours * 60 + minutes)};
}

// Intl accepts case variants, but the setting must round-trip unchanged.
// Resolve for calculation only. Factory is a tzdb placeholder, not an Intl zone.
const std::chrono::time_zone* resolve_zone(const std::string& name) {
    const auto key=lapilli::text::ascii_lower(name);
    if (key=="factory" || key=="etc/unknown") throw std::invalid_argument("Invalid IANA timezone");
    const auto& db=std::chrono::get_tzdb();
    try {
        return db.locate_zone(name);
    } catch (const std::runtime_error&) {
        for (const auto& zone:db.zones)
            if (lapilli::text::ascii_lower(zone.name())==key) return &zone;
        for (const auto& link:db.links)
            if (lapilli::text::ascii_lower(link.name())==key) return db.locate_zone(link.name());
        throw;
    }
}

bool valid_timezone(const std::string& name) {
    if (fixed_offset(name)) return true;
    try {
        (void)resolve_zone(name);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

} // namespace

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
    if (time == value.end() || !time->is_string() || !valid_time(time->get<std::string>())) {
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
        return std::string(std::chrono::current_zone()->name());
    } catch (const std::exception&) {
        return "UTC";
    }
}

std::optional<std::string> due_daily_date(const DailySettings& settings, std::chrono::system_clock::time_point now) {
    if (!settings.enabled) return std::nullopt;
    const auto instant = std::chrono::floor<std::chrono::minutes>(now);
    const auto offset = fixed_offset(settings.timezone);
    const auto local = offset
        ? std::chrono::local_time<std::chrono::minutes>{instant.time_since_epoch() + *offset}
        : resolve_zone(settings.timezone)->to_local(instant);
    const auto day = std::chrono::floor<std::chrono::days>(local);
    const std::chrono::year_month_day ymd{day};
    const long long minute = std::chrono::duration_cast<std::chrono::minutes>(local - day).count();
    const int hour = std::stoi(settings.time.substr(0, 2));
    const int min = std::stoi(settings.time.substr(3, 2));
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

std::optional<Json> DailyStore::begin_run(const std::string& day, const std::string& id, const std::string& started_at) {
    database_.exec("BEGIN IMMEDIATE");
    try {
        std::optional<Json> run;
        const bool busy =
            !database_.all("SELECT 1 FROM daily_update_runs WHERE status='running' LIMIT 1").empty() ||
            !database_.all("SELECT 1 FROM federation_operations WHERE status IN ('running','restarting','queued') LIMIT 1").empty() ||
            !database_.all("SELECT 1 FROM daily_manual_updates LIMIT 1").empty() ||
            !database_.all("SELECT 1 FROM daily_update_runs WHERE day=?", {day}).empty();
        if (!busy) {
            run = new_daily_run(id, day, started_at);
            database_.run("INSERT INTO daily_update_runs(id,day,started_at,status,payload) VALUES(?,?,?,?,?)",
                          {id, day, started_at, std::string("running"), lapilli::json::stringify(*run)});
        }
        database_.exec("COMMIT");
        return run;
    } catch (...) {
        try {
            database_.exec("ROLLBACK");
        } catch (...) {
        }
        throw;
    }
}

// src/update/daily/store.ts retryDailyRecovery. The scheduler is the only
// executor. Preserve the original journal and do not create a new run.
bool DailyStore::retry_recovery(const std::string& id) {
    database_.exec("BEGIN IMMEDIATE");
    try {
        const bool busy=
            !database_.all("SELECT 1 FROM daily_update_runs WHERE status='running' LIMIT 1").empty() ||
            !database_.all("SELECT 1 FROM daily_manual_updates LIMIT 1").empty() ||
            !database_.all("SELECT 1 FROM federation_operations WHERE status IN ('running','restarting','queued') LIMIT 1").empty();
        bool accepted=false;
        if (!busy) {
            const auto rows=database_.all("SELECT payload FROM daily_update_runs WHERE id=? AND status='failed'",{id});
            if (!rows.empty()) {
                auto run=lapilli::json::parse(std::get<std::string>(rows.front().front()));
                if (run.at("id")==id && run.at("status")=="failed" && run.at("checkpoint").is_object()) {
                    run["status"]="running";
                    run["finishedAt"]=nullptr;
                    accepted=database_.run("UPDATE daily_update_runs SET status='running',payload=? "
                                           "WHERE id=? AND status='failed'",{lapilli::json::stringify(run),id})==1;
                }
            }
        }
        database_.exec("COMMIT");
        return accepted;
    } catch (...) {
        try { database_.exec("ROLLBACK"); } catch (...) {}
        throw;
    }
}

bool DailyStore::begin_manual_update(const std::string& id) {
    database_.exec("BEGIN IMMEDIATE");
    try {
        const bool available = database_.all("SELECT 1 FROM daily_update_runs WHERE status='running' LIMIT 1").empty();
        if (available) database_.run("INSERT INTO daily_manual_updates(id) VALUES(?)", {id});
        database_.exec("COMMIT");
        return available;
    } catch (...) {
        try { database_.exec("ROLLBACK"); } catch (...) {}
        throw;
    }
}

void DailyStore::end_manual_update(const std::string& id) { database_.run("DELETE FROM daily_manual_updates WHERE id=?", {id}); }

void DailyStore::clear_manual_updates() { database_.run("DELETE FROM daily_manual_updates"); }

} // namespace excubitor::daily
