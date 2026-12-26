// Domain: logging
// The JSONL logs services write with Vestigium (src/log/vestigium-reader.ts, logs-root.ts; the format is
// LUDIARS/Vestigium DESIGN.md 2.2): <root>/<code>/YYYY-MM-DD.jsonl, one record a line.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::log {

/** sharedLogsRoot: VESTIGIUM_LOGS_DIR, else <cwd>/../logs. */
std::string shared_logs_root(const env::Reader& env, const std::string& cwd);

struct Record {
    /** Epoch milliseconds, as written. */
    double ts = 0;
    std::string level;
    std::string service;
    /** stdout, stderr, app or llm */
    std::string channel;
    std::string msg;
    std::optional<double> pid;
    /** An object or array, else unset. */
    std::optional<lapilli::Json> ctx;

    [[nodiscard]] lapilli::Json to_json() const;
};

/** parseRecord: nullopt for a line that is no record. */
std::optional<Record> parse_record(std::string_view line);

/** listVestigiumServices: the folders under the root, by name. */
std::vector<std::string> service_folders(const std::string& logs_root);
/** listFiles: the days' files of one service, newest first. */
std::vector<std::string> day_files(const std::string& service_dir);

/** recent(): the last records on one of the channels, newest first, from the last 256 KiB of each file. */
std::vector<Record> recent_records(const std::string& service_dir, const std::vector<std::string>& channels, std::size_t limit);

/** "2026-01-02" for "2026-01-02.<extension>", else "". */
std::string day_of(std::string_view name, std::string_view extension);
/** The UTC day of a time. */
std::string utc_day(double ms);

} // namespace excubitor::log
