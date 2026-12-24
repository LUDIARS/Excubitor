// Domain: logging
// The day logs that ended (src/log/parquet-compactor.ts): yesterday's JSONL file of every service becomes a
// Parquet file, checked by its row count before the JSONL file goes; Parquet files past their days go too.
#pragma once

#include "log/duckdb.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <string>

namespace excubitor::log {

struct CompactionSummary {
    std::string date;
    int compacted = 0;
    /** Files without one readable line stay. */
    int skipped = 0;
    int failed = 0;
};

/** compactPreviousDay. `duckdb` is called only when there is a file to pack; it may throw. */
CompactionSummary compact_previous_day(const std::string& logs_root, long long now_ms, const std::function<const DuckDbLibrary&()>& duckdb,
                                       const std::function<void(const std::string& code, const std::string& error)>& on_failure);

/** sweepParquetRetention: deletes the Parquet files of days before now - days; the number deleted. */
int sweep_parquet_retention(const std::string& logs_root, double days, long long now_ms);

/** millisecondsUntilHour: 1 .. 24 h. */
long long ms_until_utc_hour(int hour, long long now_ms);

} // namespace excubitor::log
