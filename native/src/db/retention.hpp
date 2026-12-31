// Domain: persistence
// The liveness_history pruning (src/db/retention.ts). Log retention belongs to the parquet compactor.
#pragma once
#include "db/sqlite.hpp"

#include <lapilli/json.hpp>

#include <cstdint>

namespace excubitor::db {

/** The catalog's `retention:` (RetentionSchema, defaults applied by the catalog loader). */
struct RetentionConfig {
    bool enabled = true;
    double liveness_hours = 168;
    double interval_min = 60;
    std::int64_t batch_rows = 50000;
};

/** Reads catalog["retention"]; a missing key keeps its default. */
RetentionConfig retention_config_of(const lapilli::Json& catalog);

/** The interval to the next sweep: interval_min minutes, never less than a minute. */
std::int64_t retention_interval_ms(const RetentionConfig& config);

/**
 * sweepRetentionOnce: deletes liveness_history rows probed before now - liveness_hours, batch_rows
 * at a time, until a batch comes back short. Returns the number of deleted rows. Throws SqliteError.
 */
std::int64_t sweep_retention_once(Database& database, const RetentionConfig& config, std::int64_t now_ms);

} // namespace excubitor::db
