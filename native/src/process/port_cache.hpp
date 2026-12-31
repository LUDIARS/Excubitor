// Domain: service-startup
#pragma once

#include "process/port_rules.hpp"
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

namespace excubitor::process {

// One coherent capture. Missing required inputs mean failure, not empty data.
// Names are optional enrichment; never carry names across PID reuse.
struct PortCapture {
    std::int64_t captured_ms = -1;
    Json services;
    std::optional<std::map<std::string, std::string>> states;
    std::optional<std::vector<RawListener>> listeners;
    std::optional<std::map<long long, std::string>> names;
    // If requested, assemble before publication. Failure rejects both views.
    std::function<Json(const PortSnapshot&)> assemble_services{};
};

// One cache per catalog/authorization scope. A worker calls refresh_if_due;
// readers never wait for collection. No thread, OS scan or distributed lock here.
class PortReportCache {
public:
    using Source = std::function<PortCapture()>;
    // Nonnegative monotonic milliseconds in the same domain as captured_ms.
    using Clock = std::function<std::int64_t()>;
    enum class Refresh { current, busy, updated, failed, expired, superseded };
    struct View {
        std::shared_ptr<const PortSnapshot> last_observed;
        std::optional<std::int64_t> captured_ms;
        bool stale = false;
        bool refreshing = false;
        bool names_available = false;
        std::shared_ptr<const PortSnapshot> fresh() const {
            return stale ? nullptr : last_observed;
        }
    };

    explicit PortReportCache(Clock clock, std::int64_t ttl_ms = 5000);
    View view() const;
    // Optionally replenish a still valid snapshot before expiry. Never extend its lifetime.
    Refresh refresh_if_due(const Source& source, std::int64_t lead_ms = 0);
    // Call on scope change. A pending capture cannot repopulate a new scope.
    void invalidate();

private:
    bool expired(std::int64_t now, std::int64_t captured) const;
    const Clock clock_;
    const std::int64_t ttl_ms_;
    mutable std::mutex mutex_;
    std::uint64_t generation_ = 0;
    View state_;
};

} // namespace excubitor::process
