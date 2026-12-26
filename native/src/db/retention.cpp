// Domain: persistence
#include "db/retention.hpp"

#include <algorithm>
#include <cmath>

namespace excubitor::db {

RetentionConfig retention_config_of(const lapilli::Json& catalog) {
    RetentionConfig config;
    if (!catalog.is_object() || !catalog.contains("retention") || !catalog["retention"].is_object()) return config;
    const auto& value = catalog["retention"];
    if (value.contains("enabled") && value["enabled"].is_boolean()) config.enabled = value["enabled"].get<bool>();
    if (value.contains("liveness_hours") && value["liveness_hours"].is_number()) config.liveness_hours = value["liveness_hours"].get<double>();
    if (value.contains("interval_min") && value["interval_min"].is_number()) config.interval_min = value["interval_min"].get<double>();
    if (value.contains("batch_rows") && value["batch_rows"].is_number()) config.batch_rows = value["batch_rows"].get<std::int64_t>();
    return config;
}

std::int64_t retention_interval_ms(const RetentionConfig& config) {
    return std::max<std::int64_t>(60'000, static_cast<std::int64_t>(config.interval_min * 60'000));
}

std::int64_t sweep_retention_once(Database& database, const RetentionConfig& config, std::int64_t now_ms) {
    // Node: now - liveness_hours * 3_600_000 (a double; probed_at is compared as a number).
    const double cutoff = static_cast<double>(now_ms) - config.liveness_hours * 3'600'000.0;
    const std::int64_t batch = std::max<std::int64_t>(1, config.batch_rows);
    std::int64_t deleted = 0;
    for (;;) {
        const int changes = database.run(
            "DELETE FROM liveness_history WHERE id IN (SELECT id FROM liveness_history WHERE probed_at < ?1 LIMIT ?2)",
            {Value{cutoff}, Value{batch}});
        deleted += changes;
        if (changes < batch) return deleted;
    }
}

} // namespace excubitor::db
