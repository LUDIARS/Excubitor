// Domain: scanner
// scanner/downtime.ts. Run only on the background reader, never on a health request.
#pragma once
#include "db/sqlite.hpp"
#include <map>

namespace excubitor::scanner {

struct Downtime {
    std::int64_t window_ms = 0, downtime_ms = 0, incidents = 0, current_down_ms = 0;
    std::optional<double> uptime_ratio;
    std::optional<std::int64_t> current_down_since, last_probe_at, last_ok_at, last_down_at;
};

// One ordered query, including the last sample before the start of each window.
// Codes with no samples are absent, not marked as healthy.
std::map<std::string, Downtime> read_downtime(db::Database& database, const std::vector<std::string>& codes,
                                             std::int64_t now, std::int64_t window_ms = 86400000);

} // namespace excubitor::scanner
