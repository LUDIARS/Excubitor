// Domain: logging
// queryLogs (src/log/query-engine.ts): the past logs under the shared root, between two times. A day is a
// JSONL file or, once packed, a Parquet file (which wins when both are there); Parquet needs DuckDB.
#pragma once

#include "log/duckdb.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::log {

struct LogQuery {
    std::optional<std::set<std::string>> codes;
    /** Epoch milliseconds, both ends included. */
    double from = 0;
    double to = 0;
    std::optional<std::string> level;
    /** In any case. */
    std::string contains;
    std::size_t limit = 300;
};

struct FoundLine {
    std::string code;
    double ts = 0;
    std::optional<std::string> level;
    std::optional<std::string> channel;
    std::string line;

    [[nodiscard]] lapilli::Json to_json() const;
};

/** Newest first. `duckdb` is called only when a Parquet file is in the range. Throws std::runtime_error. */
std::vector<FoundLine> query_logs(const std::string& logs_root, const LogQuery& query, const std::function<const DuckDbLibrary&()>& duckdb);

/**
 * Date.parse for ISO 8601: a date (UTC), or a date and time with a zone, or without one (local time);
 * a run of digits is epoch milliseconds. nullopt for anything else.
 */
std::optional<double> parse_timestamp(const std::string& text);

} // namespace excubitor::log
