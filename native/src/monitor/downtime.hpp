// Domain: scanner
// @spec 18. v0.9 — 監視ループの軽量化と拠点メッシュ
// Downtime read from liveness_history (src/scanner/downtime.ts): how long a service was down in the last
// minutes, how often, and since when it is down now.
#pragma once

#include "db/shared_database.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::monitor {

struct LivenessSample {
    long long t = 0;
    bool ok = false;
};

struct DowntimeSummary {
    long long window_ms = 0;
    long long downtime_ms = 0;
    std::optional<double> uptime_ratio;
    int incidents = 0;
    std::optional<long long> current_down_since;
    long long current_down_ms = 0;
    std::optional<long long> last_probe_at;
    std::optional<long long> last_ok_at;
    std::optional<long long> last_down_at;

    [[nodiscard]] lapilli::Json to_json() const;
};

/** computeDowntimeSummary. The samples may come in any order; one before `since` carries the state in. */
DowntimeSummary compute_downtime(std::vector<LivenessSample> samples, long long since, long long now, long long window_ms);

/**
 * downtimeSummariesForServices with its 5-second cache.
 * Thread-safety: thread-safe (mutex_ guards the cache, SharedDatabase the rows). Reentrancy: calls only now_ms, without the lock held.
 */
class DowntimeReader {
public:
    DowntimeReader(db::SharedDatabase& database, std::function<long long()> now_ms) : database_(database), now_ms_(std::move(now_ms)) {}

    std::map<std::string, DowntimeSummary> read(std::vector<std::string> codes, double window_min = 24 * 60);

private:
    struct Cached {
        long long captured_at;
        std::map<std::string, DowntimeSummary> value;
    };
    db::SharedDatabase& database_;
    std::function<long long()> now_ms_;
    std::mutex mutex_;
    std::map<std::string, Cached> cache_;
};

} // namespace excubitor::monitor
