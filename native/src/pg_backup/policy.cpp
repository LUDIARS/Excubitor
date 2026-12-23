#include "pg_backup/policy.hpp"

#include "common/iso_datetime.hpp"
#include "process/process_log.hpp"

#include <lapilli/url.hpp>

#include <algorithm>
#include <ctime>
#include <regex>
#include <stdexcept>

namespace excubitor::pg_backup {
namespace {

constexpr int kSweepStart = 60;
constexpr int kSweepEnd = 180;

/** Whole days written as digits. */
std::optional<long long> positive_days(const std::string& text) {
    if (text.empty() || text[0] == '0' || text.size() > 15 || text.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
    return std::stoll(text);
}

std::tm local_parts(long long ms) {
    const auto seconds = static_cast<std::time_t>(ms / 1000);
    std::tm parts{};
#ifdef _WIN32
    localtime_s(&parts, &seconds);
#else
    localtime_r(&seconds, &parts);
#endif
    return parts;
}

std::vector<RetentionViolation> periods(const env::Reader& env) {
    std::vector<RetentionViolation> all;
    for (const auto& database : databases()) {
        for (const auto& item : database.included) {
            long long days = item.days;
            if (const auto given = item.env.empty() ? std::nullopt : env.get(item.env); given && !given->empty()) {
                const auto parsed = positive_days(*given);
                if (!parsed) throw std::runtime_error("a retention env value must be a positive whole number of days");
                days = *parsed;
            }
            all.push_back({database.name, item.what, days});
        }
    }
    return all;
}

lapilli::Json period_json(const RetentionViolation& period) {
    lapilli::Json json = lapilli::Json::object();
    json["database"] = period.database;
    json["what"] = period.what;
    json["days"] = period.days;
    return json;
}

} // namespace

const std::vector<BackupDatabase>& databases() {
    static const std::vector<BackupDatabase> kDatabases{
        {"concordia", "concordia_app", "concordia",
         // The first four move to zip files and are deleted after 7 days; the bodies of delivered inputs go after 3.
         {"transcript_logs", "session_messages", "rules_log", "session_stats", "conversation_inputs"},
         {{"message bodies (chat_messages, delegation prompts, subsidiary requests, ...)", 30, "CONCORDIA_HUMAN_MESSAGE_BODY_RETENTION_DAYS"},
          {"session_events", 30, "CONCORDIA_PURGE_AFTER_DAYS"},
          {"cost_one_shot_calls.prompt", 30, "CONCORDIA_ONE_SHOT_PROMPT_RETENTION_DAYS"},
          {"cost_one_shot_calls rows", 180, "CONCORDIA_ONE_SHOT_AUDIT_RETENTION_DAYS"},
          {"platform IDs in metadata, privacy_erasure_log", 180, "CONCORDIA_PERSONAL_METADATA_RETENTION_DAYS"}},
         {{"retention-sweep", "Run the Concordia T8 retention sweep once against the restored database"},
          {"re-erasure", "Redo every per-person and per-message erasure recorded in the re-erasure queue against the restored database"}}},
        {"revisor", "revisor_app", "revisor",
         {},
         {{"settled review jobs", 30},
          {"push handoff contents", 30},
          {"pull request blobs (Anatomia, review reports)", 90},
          {"pull request identifiers and bodies", 180},
          {"pull request records, push handoff markers", 365}},
         {{"retention-sweep", "Run the Revisor state retention once against the restored database"}}},
    };
    return kDatabases;
}

const BackupDatabase& find_database(const std::string& name) {
    for (const auto& database : databases()) {
        if (database.name == name) return database;
    }
    throw std::runtime_error("unknown database: " + name);
}

long long retention_days(const env::Reader& env) {
    const std::string raw = env.get("PG_BACKUP_RETENTION_DAYS").value_or("");
    if (raw.empty()) return 3;
    const auto days = positive_days(raw);
    if (!days) throw std::runtime_error("PG_BACKUP_RETENTION_DAYS must be a positive whole number of days");
    return *days;
}

int schedule_minute(const env::Reader& env) {
    static const std::regex kTime("([01][0-9]|2[0-3]):([0-5][0-9])");
    std::string raw = env.get("PG_BACKUP_AT").value_or("");
    if (raw.empty()) raw = "03:30";
    std::smatch parts;
    if (!std::regex_match(raw, parts, kTime)) throw std::runtime_error("PG_BACKUP_AT must be HH:MM");
    const int minute = std::stoi(parts[1]) * 60 + std::stoi(parts[2]);
    if (minute >= kSweepStart && minute < kSweepEnd) throw std::runtime_error("PG_BACKUP_AT falls in the retention sweep window (01:00-02:59); take the backup after it");
    return minute;
}

std::vector<RetentionViolation> retention_violations(long long generation_days, const env::Reader& env) {
    auto all = periods(env);
    std::erase_if(all, [generation_days](const auto& period) { return period.days >= generation_days; });
    return all;
}

lapilli::Json check_retention(long long generation_days, const env::Reader& env) {
    const auto all = periods(env);
    const auto shortest = std::min_element(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.days < b.days; });
    const auto violations = retention_violations(generation_days, env);
    lapilli::Json check = lapilli::Json::object();
    check["ok"] = violations.empty();
    check["generationDays"] = generation_days;
    check["shortest"] = period_json(*shortest);
    check["violations"] = lapilli::Json::array();
    for (const auto& period : violations) check["violations"].push_back(period_json(period));
    return check;
}

ReaderConnection parse_reader_url(const std::string& url) {
    static const std::regex kUrl("([A-Za-z][A-Za-z0-9+.-]*)://(?:([^:@/?#]*)(?::([^@/?#]*))?@)?([^:/?#]*)(?::([0-9]*))?(?:[/?#].*)?");
    const std::string name = kReaderUrlEntry;
    if (url.empty()) throw std::runtime_error(name + " is not set; run `npm run local-postgres -- roles` and `npm run pg-backup -- key`, then restart pg-backup");
    std::smatch parts;
    if (!std::regex_match(url, parts, kUrl)) throw std::runtime_error(name + " is not a URL");
    if (parts[1] != "postgres" && parts[1] != "postgresql") throw std::runtime_error(name + " is not a postgres URL");
    if (parts[4] != "127.0.0.1") throw std::runtime_error(name + " must point at 127.0.0.1");
    if (parts[2] != kReaderRole) throw std::runtime_error(name + " must use the " + kReaderRole + " role");
    const std::string port = parts[5];
    if (port.empty() || port.size() > 5 || std::stoi(port) < 1 || std::stoi(port) > 65535) throw std::runtime_error(name + " has no port");
    const std::string password = lapilli::url::percent_decode(parts[3].str());
    if (password.empty()) throw std::runtime_error(name + " has no password");
    return {password, std::stoi(port)};
}

const std::string& ident(const std::string& name) {
    static const std::regex kName("[a-z_][a-z0-9_]{0,62}");
    if (!std::regex_match(name, kName)) throw std::runtime_error("unexpected identifier: " + name);
    return name;
}

std::string quote_qualified(const std::string& schema, const std::string& table) {
    const auto quoted = [](const std::string& text) {
        std::string out = "\"";
        for (const char c : text) out += c == '"' ? std::string("\"\"") : std::string(1, c);
        return out + "\"";
    };
    return quoted(schema) + "." + quoted(table);
}

std::string stamp_of(long long ms) {
    std::string text = process::iso_time(ms).substr(0, 19);
    std::erase_if(text, [](char c) { return c == '-' || c == ':'; });
    return text + "Z";
}

std::optional<long long> parse_stamp(const std::string& stamp) {
    static const std::regex kStamp("[0-9]{8}T[0-9]{6}Z");
    if (!std::regex_match(stamp, kStamp)) return std::nullopt;
    const auto part = [&stamp](std::size_t at, std::size_t count) { return stamp.substr(at, count); };
    return parse_iso_datetime(part(0, 4) + "-" + part(4, 2) + "-" + part(6, 2) + "T" + part(9, 2) + ":" + part(11, 2) + ":" + part(13, 2) + "Z");
}

std::string restored_name(const std::string& database, const std::string& kind, long long ms) {
    std::string digits = stamp_of(ms);
    std::erase_if(digits, [](char c) { return c == 'T' || c == 'Z'; });
    return ident(database + "_" + kind + "_" + digits);
}

bool in_sweep_window(long long now_ms) {
    const std::tm now = local_parts(now_ms);
    const int minute = now.tm_hour * 60 + now.tm_min;
    return minute >= kSweepStart && minute < kSweepEnd;
}

long long latest_slot(long long now_ms, int minute) {
    std::tm slot = local_parts(now_ms);
    const auto at = [&slot, minute] {
        slot.tm_hour = minute / 60;
        slot.tm_min = minute % 60;
        slot.tm_sec = 0;
        slot.tm_isdst = -1;
        return static_cast<long long>(std::mktime(&slot)) * 1000;
    };
    const long long today = at();
    if (today <= now_ms) return today;
    slot.tm_mday -= 1;
    return at();
}

bool backup_due(long long now_ms, int minute, std::optional<long long> last_run_ms) {
    if (in_sweep_window(now_ms)) return false;
    return !last_run_ms || *last_run_ms < latest_slot(now_ms, minute);
}

} // namespace excubitor::pg_backup
