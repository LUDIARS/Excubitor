// Domain: logging
#include "log/parquet_compactor.hpp"

#include "common/node_path.hpp"
#include "log/file_range.hpp"
#include "log/vestigium.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <filesystem>
#include <optional>

namespace excubitor::log {
namespace {

constexpr long long kDayMs = 86400000;

std::string count_rows(DuckDb& database, const std::string& source) {
    const auto rows = database.query("SELECT COUNT(*) FROM " + source);
    if (rows.size() != 1 || !rows[0][0]) throw DuckDbError("DuckDB returned an invalid row count");
    return *rows[0][0];
}

std::string parquet_source(const std::string& file) { return "read_parquet(" + duckdb_string(file) + ")"; }

/** false: no readable line. */
bool compact_file(DuckDb& database, const std::string& jsonl) {
    const std::string parquet = jsonl.substr(0, jsonl.size() - 5) + "parquet";
    const std::string source = "read_json_auto(" + duckdb_string(jsonl) + ", format='newline_delimited', ignore_errors=true)";
    const std::string source_rows = count_rows(database, source);
    if (source_rows == "0") return false;
    if (file_size(parquet)) {
        const std::string rows = count_rows(database, parquet_source(parquet));
        if (rows != source_rows) throw DuckDbError("existing parquet row count mismatch (" + rows + " != " + source_rows + ")");
        std::filesystem::remove(lapilli::fs::from_utf8(jsonl));
        return true;
    }
    const std::string temporary = parquet + "." + lapilli::crypto::random_hex(8) + ".tmp";
    struct Remove {
        std::filesystem::path path;
        ~Remove() {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    } cleanup{lapilli::fs::from_utf8(temporary)};
    (void)database.query("COPY (SELECT * FROM " + source + ") TO " + duckdb_string(temporary) + " (FORMAT PARQUET, COMPRESSION ZSTD)");
    const std::string rows = count_rows(database, parquet_source(temporary));
    if (rows != source_rows) throw DuckDbError("parquet row count mismatch (" + rows + " != " + source_rows + ")");
    std::filesystem::rename(cleanup.path, lapilli::fs::from_utf8(parquet));
    std::filesystem::remove(lapilli::fs::from_utf8(jsonl));
    return true;
}

} // namespace

CompactionSummary compact_previous_day(const std::string& logs_root, long long now_ms, const std::function<const DuckDbLibrary&()>& duckdb,
                                       const std::function<void(const std::string& code, const std::string& error)>& on_failure) {
    CompactionSummary summary;
    summary.date = utc_day(static_cast<double>(now_ms - kDayMs));
    std::optional<DuckDb> database;
    for (const auto& code : service_folders(logs_root)) {
        const std::string file = node_path::join(node_path::join(logs_root, code), summary.date + ".jsonl");
        if (!file_size(file)) continue;
        if (!database) database.emplace(duckdb());
        try {
            ++(compact_file(*database, file) ? summary.compacted : summary.skipped);
        } catch (const std::exception& error) {
            ++summary.failed;
            on_failure(code, error.what());
        }
    }
    return summary;
}

int sweep_parquet_retention(const std::string& logs_root, double days, long long now_ms) {
    const std::string cutoff = utc_day(static_cast<double>(now_ms) - days * static_cast<double>(kDayMs));
    int deleted = 0;
    for (const auto& code : service_folders(logs_root)) {
        std::vector<std::filesystem::path> old;
        for (const auto& entry : std::filesystem::directory_iterator(lapilli::fs::from_utf8(node_path::join(logs_root, code)))) {
            const std::string day = day_of(lapilli::fs::to_utf8(entry.path().filename()), "parquet");
            if (!day.empty() && day < cutoff) old.push_back(entry.path());
        }
        for (const auto& path : old) deleted += std::filesystem::remove(path) ? 1 : 0;
    }
    return deleted;
}

long long ms_until_utc_hour(int hour, long long now_ms) {
    const long long wait = hour * 3600000LL - now_ms % kDayMs;
    return wait > 0 ? wait : wait + kDayMs;
}

} // namespace excubitor::log
