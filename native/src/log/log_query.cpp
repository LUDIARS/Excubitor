// Domain: logging
#include "log/log_query.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/number_text.hpp"
#include "log/file_range.hpp"
#include "log/vestigium.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <filesystem>
#include <map>
#include <regex>

namespace excubitor::log {
namespace {

struct Files {
    std::string code;
    std::vector<std::string> paths;
};

bool newer(const FoundLine& a, const FoundLine& b) { return a.ts > b.ts; }

/** The day files in range of the asked services: {jsonl, parquet}. */
std::pair<std::vector<Files>, std::vector<Files>> files_in_range(const std::string& logs_root, const LogQuery& query) {
    const std::string first = utc_day(query.from);
    const std::string last = utc_day(query.to);
    std::pair<std::vector<Files>, std::vector<Files>> out;
    for (const auto& code : service_folders(logs_root)) {
        if (query.codes && query.codes->count(code) == 0) continue;
        const std::string dir = node_path::join(logs_root, code);
        std::map<std::string, std::pair<bool, bool>> days;
        for (const auto& entry : std::filesystem::directory_iterator(lapilli::fs::from_utf8(dir))) {
            const std::string name = lapilli::fs::to_utf8(entry.path().filename());
            for (const bool parquet : {false, true}) {
                const std::string day = day_of(name, parquet ? "parquet" : "jsonl");
                if (day.empty() || day < first || day > last) continue;
                (parquet ? days[day].second : days[day].first) = true;
            }
        }
        Files jsonl{code, {}};
        Files parquet{code, {}};
        for (const auto& [day, found] : days) {
            if (found.second) parquet.paths.push_back(node_path::join(dir, day + ".parquet"));
            else jsonl.paths.push_back(node_path::join(dir, day + ".jsonl"));
        }
        if (!jsonl.paths.empty()) out.first.push_back(std::move(jsonl));
        if (!parquet.paths.empty()) out.second.push_back(std::move(parquet));
    }
    return out;
}

std::vector<FoundLine> query_jsonl(const std::vector<Files>& files, const LogQuery& query) {
    const std::string contains = lapilli::text::ascii_lower(query.contains);
    std::vector<FoundLine> found;  // a heap with the oldest line on top
    for (const auto& service : files) {
        for (const auto& path : service.paths) {
            for_each_line(path, [&](std::string_view line) {
                auto record = parse_record(line);
                if (!record || record->ts < query.from || record->ts > query.to) return;
                if (query.level && record->level != *query.level) return;
                if (found.size() >= query.limit && record->ts <= found.front().ts) return;
                if (!contains.empty() && lapilli::text::ascii_lower(record->msg).find(contains) == std::string::npos) return;
                if (found.size() >= query.limit) {
                    std::pop_heap(found.begin(), found.end(), newer);
                    found.pop_back();
                }
                found.push_back({service.code, record->ts, std::move(record->level), std::move(record->channel), std::move(record->msg)});
                std::push_heap(found.begin(), found.end(), newer);
            });
        }
    }
    std::sort(found.begin(), found.end(), newer);
    return found;
}

std::vector<FoundLine> query_parquet(const std::vector<Files>& files, const LogQuery& query, const DuckDbLibrary& library) {
    std::string scans;
    for (const auto& service : files) {
        std::string list;
        for (const auto& path : service.paths) list += (list.empty() ? "" : ", ") + duckdb_string(path);
        if (!scans.empty()) scans += " UNION ALL ";
        scans += "SELECT " + duckdb_string(service.code) +
                 " AS code, TRY_CAST(ts AS BIGINT) AS ts, TRY_CAST(level AS VARCHAR) AS level, TRY_CAST(channel AS VARCHAR) AS channel,"
                 " TRY_CAST(msg AS VARCHAR) AS line FROM read_parquet([" + list + "], union_by_name=true)";
    }
    std::string where = "ts IS NOT NULL AND line IS NOT NULL AND ts >= $from AND ts <= $to";
    std::vector<DuckDb::Parameter> values{{"from", query.from}, {"to", query.to}};
    if (query.level) {
        where += " AND level = $level";
        values.emplace_back("level", *query.level);
    }
    if (!query.contains.empty()) {
        where += " AND contains(lower(line), lower($contains))";
        values.emplace_back("contains", query.contains);
    }
    DuckDb database(library);
    std::vector<FoundLine> found;
    for (auto& row : database.query("SELECT code, ts, level, channel, line FROM (" + scans + ") AS log_lines WHERE " + where +
                                    " ORDER BY ts DESC LIMIT " + std::to_string(query.limit), values)) {
        if (!row[0] || !row[1] || !row[4]) throw DuckDbError("DuckDB returned an invalid log row");
        found.push_back({*row[0], lapilli::js_math::js_to_number(*row[1]), std::move(row[2]), std::move(row[3]), std::move(*row[4])});
    }
    return found;
}

} // namespace

lapilli::Json FoundLine::to_json() const {
    lapilli::Json out = lapilli::Json::object();
    out["code"] = code;
    out["ts"] = ts;
    out["level"] = fields::or_null(level);
    out["channel"] = fields::or_null(channel);
    out["line"] = line;
    return out;
}

std::vector<FoundLine> query_logs(const std::string& logs_root, const LogQuery& query, const std::function<const DuckDbLibrary&()>& duckdb) {
    const auto [jsonl, parquet] = files_in_range(logs_root, query);
    auto found = query_jsonl(jsonl, query);
    if (parquet.empty()) return found;
    auto packed = query_parquet(parquet, query, duckdb());
    found.insert(found.end(), std::make_move_iterator(packed.begin()), std::make_move_iterator(packed.end()));
    std::stable_sort(found.begin(), found.end(), newer);
    if (found.size() > query.limit) found.resize(query.limit);
    return found;
}

std::optional<double> parse_timestamp(const std::string& text) {
    // The end of a JavaScript date: +-8.64e15 ms.
    const auto in_range = [](double ms) { return std::abs(ms) <= 8.64e15 ? std::optional<double>(ms) : std::nullopt; };
    if (!text.empty() && text.find_first_not_of("0123456789") == std::string::npos) return in_range(lapilli::js_math::js_to_number(text));
    static const std::regex kIso(R"((\d{4})-(\d{2})-(\d{2})(?:[T ](\d{2}):(\d{2})(?::(\d{2})(?:\.(\d{1,9}))?)?(Z|[+-]\d{2}:?\d{2})?)?)");
    std::smatch match;
    if (text.size() > 64 || !std::regex_match(text, match, kIso)) return std::nullopt;
    const auto part = [&match](std::size_t index) { return match[index].matched ? require_integer<int>(match[index].str()) : 0; };
    const std::chrono::year_month_day day{std::chrono::year(part(1)), std::chrono::month(static_cast<unsigned>(part(2))),
                                          std::chrono::day(static_cast<unsigned>(part(3)))};
    const int hour = part(4);
    const int minute = part(5);
    const int second = part(6);
    if (!day.ok() || hour > 24 || minute > 59 || second > 59 || (hour == 24 && (minute > 0 || second > 0))) return std::nullopt;
    const double millis = match[7].matched ? require_integer<int>((match[7].str() + "00").substr(0, 3)) : 0;
    double seconds = static_cast<double>(std::chrono::sys_days(day).time_since_epoch().count()) * 86400.0 + hour * 3600 + minute * 60 + second;
    if (const std::string zone = match[8].str(); !zone.empty() && zone != "Z") {
        const int offset = require_integer<int>(zone.substr(1, 2)) * 60 + require_integer<int>(zone.substr(zone.size() - 2));
        seconds -= (zone[0] == '-' ? -60 : 60) * offset;
    } else if (zone.empty() && match[4].matched) {
        std::tm local{};
        local.tm_year = part(1) - 1900;
        local.tm_mon = part(2) - 1;
        local.tm_mday = part(3);
        local.tm_hour = hour;
        local.tm_min = minute;
        local.tm_sec = second;
        local.tm_isdst = -1;
        const std::time_t time = std::mktime(&local);
        if (time == static_cast<std::time_t>(-1)) return std::nullopt;
        seconds = static_cast<double>(time);
    }
    return in_range(seconds * 1000 + millis);
}

} // namespace excubitor::log
