// Domain: intrusion
#include "security_defense/store.hpp"

#include "common/json_fields.hpp"
#include "common/private_file.hpp"
#include "process/process_log.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <set>

namespace excubitor::security_defense {
namespace {

constexpr long long kDayMs = 86400000;
constexpr long long kJstMs = 9 * 3600000;
constexpr std::int64_t kMostADay = 1000;

const char* const kTables = R"(
CREATE TABLE IF NOT EXISTS defense_counts(day TEXT,service TEXT,reason TEXT,action TEXT,status INTEGER,count INTEGER,
  PRIMARY KEY(day,service,reason,action,status));
CREATE TABLE IF NOT EXISTS defense_findings(day TEXT,rule TEXT,asset TEXT,count INTEGER,firstAt INTEGER,lastAt INTEGER,
  PRIMARY KEY(day,rule,asset));
CREATE TABLE IF NOT EXISTS defense_coverage(day TEXT,source TEXT,state TEXT,count INTEGER,firstAt INTEGER,lastAt INTEGER,
  PRIMARY KEY(day,source,state));
CREATE TABLE IF NOT EXISTS defense_reports(day TEXT PRIMARY KEY,delivery TEXT,body TEXT);
CREATE TABLE IF NOT EXISTS defense_state(key TEXT PRIMARY KEY,value TEXT);
CREATE TABLE IF NOT EXISTS defense_metrics(day TEXT,name TEXT,value INTEGER,PRIMARY KEY(day,name));
CREATE TABLE IF NOT EXISTS defense_network(day TEXT,ip TEXT,detail TEXT,count INTEGER,firstAt INTEGER,lastAt INTEGER,firstSeenAt INTEGER,lastSeenAt INTEGER,
  PRIMARY KEY(day,ip,detail));
)";

std::int64_t rows_of_day(db::Database& database, const std::string& table, const std::string& day) {
    return db::as_integer(database.all("SELECT count(*) FROM " + table + " WHERE day=?1", {day}).at(0).at(0)).value_or(0);
}

void add_coverage(db::Database& database, long long at, const std::string& source, const std::string& state) {
    database.run("INSERT INTO defense_coverage VALUES(?1,?2,?3,1,?4,?4) ON CONFLICT(day,source,state) DO UPDATE SET count=count+1,lastAt=excluded.lastAt",
                 {jst_day(at), source, state, std::int64_t{at}});
}

/** No control characters and nothing a message would read as markup or a mention. */
std::string label(const std::string& text) {
    std::string out;
    for (const char c : text) {
        const auto code = static_cast<unsigned char>(c);
        out += code < 0x20 || code == 0x7f || c == '@' || c == '`' || c == '<' || c == '>' ? '_' : c;
    }
    return lapilli::text::js_slice(out, 0, 253);
}

/** Each once, in the order they came, at most `most`. */
template <typename Value>
std::vector<Value> first_different(const std::vector<Value>& values, std::size_t most) {
    std::vector<Value> out;
    for (const Value& value : values) {
        if (out.size() < most && std::find(out.begin(), out.end(), value) == out.end()) out.push_back(value);
    }
    return out;
}

std::vector<std::string> sorted_texts(std::vector<std::string> texts) {
    std::sort(texts.begin(), texts.end(), lapilli::text::JsLess{});
    return texts;
}

} // namespace

std::string jst_day(long long at) { return process::iso_time(at + kJstMs).substr(0, 10); }

std::optional<std::string> report_day(long long at, int hour) {
    const long long hours = (at + kJstMs) / 3600000 % 24;
    return hours >= hour ? std::optional(jst_day(at - kDayMs)) : std::nullopt;
}

std::optional<Json> network_evidence(const netwatch::AssessedDestination& found) {
    const netwatch::Destination& destination = found.destination;
    if (netwatch::ip_family(destination.remote) == 0 || found.reasons.empty()) return std::nullopt;
    auto ports = first_different(destination.ports, 8);
    std::sort(ports.begin(), ports.end());
    std::vector<std::string> domains;
    for (const std::string& domain : destination.domains) domains.push_back(label(domain));
    std::vector<netwatch::TrafficOwner> owners(destination.owners.begin(),
                                               destination.owners.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(destination.owners.size(), 8)));
    std::stable_sort(owners.begin(), owners.end(), [](const auto& a, const auto& b) { return a.pid < b.pid; });
    Json out = Json::object();
    out["ip"] = lapilli::text::ascii_lower(destination.remote);
    out["country"] = fields::or_null(destination.country);
    out["ports"] = ports;
    out["domains"] = sorted_texts(first_different(domains, 16));
    out["owners"] = Json::array();
    for (const auto& owner : owners) {
        Json row = Json::object();
        row["pid"] = owner.pid;
        row["name"] = owner.name ? Json(label(*owner.name)) : Json(nullptr);
        row["service"] = owner.service ? Json(label(*owner.service)) : Json(nullptr);
        out["owners"].push_back(std::move(row));
    }
    out["reasons"] = sorted_texts(first_different(found.reasons, found.reasons.size()));
    out["firstSeenAt"] = destination.first_seen_ms;
    out["lastSeenAt"] = destination.last_seen_ms;
    return out;
}

DefenseStore::DefenseStore(const std::string& path) {
    database_ = std::make_unique<db::SharedDatabase>(create_private_parent(path), true);
    database_->with([](db::Database& database) {
        database.exec("PRAGMA journal_mode = WAL");
        database.exec(kTables);
    });
}

void DefenseStore::count(long long at, const std::string& service, const std::string& reason, const std::string& action, int status) {
    database_->with([&](db::Database& database) {
        database.run("INSERT INTO defense_counts VALUES(?1,?2,?3,?4,?5,1) ON CONFLICT(day,service,reason,action,status) DO UPDATE SET count=count+1",
                     {jst_day(at), service, reason, action, std::int64_t{status}});
    });
}

void DefenseStore::metric(long long at, const std::string& name, long long value) {
    database_->with([&](db::Database& database) {
        const std::string day = jst_day(at);
        const bool full = rows_of_day(database, "defense_metrics", day) >= kMostADay;
        database.run("INSERT INTO defense_metrics VALUES(?1,?2,?3) ON CONFLICT(day,name) DO UPDATE SET value=value+excluded.value",
                     {day, full ? "metric_capacity_overflow" : name, std::int64_t{value}});
    });
}

void DefenseStore::finding(long long at, const std::string& rule, const std::string& asset) {
    database_->with([&](db::Database& database) {
        const std::string day = jst_day(at);
        const bool full = rows_of_day(database, "defense_findings", day) >= kMostADay;
        database.run("INSERT INTO defense_findings VALUES(?1,?2,?3,1,?4,?4) ON CONFLICT(day,rule,asset) DO UPDATE SET count=count+1,lastAt=excluded.lastAt",
                     {day, full ? "finding_capacity" : rule, full ? "overflow" : asset, std::int64_t{at}});
    });
}

void DefenseStore::coverage(long long at, const std::string& source, const std::string& state) {
    database_->with([&](db::Database& database) { add_coverage(database, at, source, state); });
}

void DefenseStore::network(long long at, const Json& evidence) {
    Json detail = evidence;
    detail.erase("firstSeenAt");
    detail.erase("lastSeenAt");
    const std::string text = lapilli::json::stringify(detail);
    const std::string ip = fields::text_or_empty(evidence, "ip");
    const auto seen = [&evidence](const char* key) { return static_cast<std::int64_t>(fields::number(evidence, key).value_or(0)); };
    database_->with([&](db::Database& database) {
        const std::string day = jst_day(at);
        const bool known = !database.all("SELECT 1 FROM defense_network WHERE day=?1 AND ip=?2 AND detail=?3", {day, ip, text}).empty();
        if (!known && rows_of_day(database, "defense_network", day) >= kMostADay) {
            add_coverage(database, at, "network_evidence", "capacity");
            return;
        }
        database.run(
            "INSERT INTO defense_network VALUES(?1,?2,?3,1,?4,?4,?5,?6) ON CONFLICT(day,ip,detail) DO UPDATE SET count=count+1,lastAt=excluded.lastAt,"
            "firstSeenAt=MIN(firstSeenAt,excluded.firstSeenAt),lastSeenAt=MAX(lastSeenAt,excluded.lastSeenAt)",
            {day, ip, text, std::int64_t{at}, seen("firstSeenAt"), seen("lastSeenAt")});
    });
}

Json DefenseStore::network_rows(const std::string& day) {
    const Json rows = database_->with([&day](db::Database& database) {
        return database.objects("SELECT detail,count,firstAt,lastAt,firstSeenAt,lastSeenAt FROM defense_network WHERE day=?1 ORDER BY lastAt DESC", {day});
    });
    Json out = Json::array();
    for (const Json& row : rows) {
        Json entry = lapilli::json::parse(fields::text_or_empty(row, "detail"));
        for (const auto& [key, value] : row.items()) {
            if (key != "detail") entry[key] = value;
        }
        out.push_back(std::move(entry));
    }
    return out;
}

Json DefenseStore::coverage_rows(const std::string& day) {
    return database_->with(
        [&day](db::Database& database) { return database.objects("SELECT source,state,count,firstAt,lastAt FROM defense_coverage WHERE day=?1", {day}); });
}

Json DefenseStore::data(const std::string& day) {
    Json out = Json::object();
    out["day"] = day;
    out["network"] = network_rows(day);
    database_->with([&](db::Database& database) {
        out["counts"] = database.objects("SELECT service,reason,action,status,count FROM defense_counts WHERE day=?1 ORDER BY count DESC", {day});
        out["findings"] = database.objects("SELECT rule,asset,count,firstAt,lastAt FROM defense_findings WHERE day=?1 ORDER BY lastAt DESC", {day});
    });
    out["coverage"] = coverage_rows(day);
    out["metrics"] = database_->with(
        [&day](db::Database& database) { return database.objects("SELECT name,value FROM defense_metrics WHERE day=?1 ORDER BY value DESC", {day}); });
    return out;
}

std::optional<std::string> DefenseStore::state(const std::string& key) {
    const auto rows = database_->with([&key](db::Database& database) { return database.all("SELECT value FROM defense_state WHERE key=?1", {key}); });
    return rows.empty() ? std::nullopt : db::as_text(rows.front().at(0));
}

void DefenseStore::set_state(const std::string& key, const std::string& value) {
    database_->with([&](db::Database& database) {
        database.run("INSERT INTO defense_state VALUES(?1,?2) ON CONFLICT(key) DO UPDATE SET value=excluded.value", {key, value});
    });
}

bool DefenseStore::claim_report(const std::string& day, const std::string& body) {
    return database_->with([&](db::Database& database) {
        return database.run("INSERT OR IGNORE INTO defense_reports VALUES(?1,'attempted_unknown',?2)", {day, body}) == 1;
    });
}

void DefenseStore::delivered(const std::string& day) {
    database_->with([&day](db::Database& database) { database.run("UPDATE defense_reports SET delivery='sent' WHERE day=?1", {day}); });
}

std::vector<SavedReport> DefenseStore::reports() {
    const auto rows = database_->with([](db::Database& database) { return database.all("SELECT day,delivery,body FROM defense_reports ORDER BY day DESC LIMIT 30"); });
    std::vector<SavedReport> out;
    for (const auto& row : rows) {
        out.push_back({db::as_text(row.at(0)).value_or(""), db::as_text(row.at(1)).value_or(""), db::as_text(row.at(2)).value_or("")});
    }
    return out;
}

void DefenseStore::prune(long long now) {
    const std::string before = jst_day(now - 90 * kDayMs);
    database_->with([&before](db::Database& database) {
        for (const char* table : {"defense_counts", "defense_findings", "defense_coverage", "defense_reports", "defense_metrics", "defense_network"}) {
            database.run(std::string("DELETE FROM ") + table + " WHERE day < ?1", {before});
        }
    });
}

} // namespace excubitor::security_defense
