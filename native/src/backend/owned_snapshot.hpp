// Domain: http-api
#pragma once

#include "backend/monitor_reads.hpp"
#include "backend/process_samples.hpp"
#include <atomic>
#include <cmath>
#include <limits>

namespace excubitor::backend {

// One registration per lifetime. Never derive a procfs target from SQLite.
// The collector is the only publisher. A detached reader cannot resurrect
// a revoked generation or discard a newer one.
class OwnedSnapshot {
    const std::int64_t pid_, parent_;
    const std::function<bool()> registered_;
    mutable std::atomic<std::shared_ptr<const MonitorSnapshot>> current_{};

    bool allowed() const {
        try { return registered_ && registered_(); }
        catch (const std::exception&) { return false; }
    }
public:
    OwnedSnapshot(std::int64_t pid, std::int64_t parent, std::function<bool()> registered)
        : pid_(pid), parent_(parent), registered_(std::move(registered)) {}

    void clear() { current_.store(nullptr); }

    // Call only after a committed tick. A failed scan leaves the previous
    // timestamp untouched. Empty success requires a confirmed, reaped child.
    void publish(const ProcessBatch& batch, bool reaped) {
        if (batch.sampled_at < 0) return;
        if (pid_ <= 0 || parent_ <= 0 || pid_ == parent_ || !allowed() ||
            batch.rows.size() != (reaped ? 0u : 1u)) return clear();
        MonitorSnapshot next{batch.sampled_at,{}};
        if (!reaped) {
            const auto& row = batch.rows.front();
            if (row.pid != pid_ || row.parent != parent_ || !row.rss ||
                *row.rss > static_cast<memory::Bytes>(std::numeric_limits<std::int64_t>::max()) ||
                (row.cpu_ms && (!std::isfinite(*row.cpu_ms) || *row.cpu_ms < 0))) return clear();
            next.processes.push_back({pid_,parent_,static_cast<std::int64_t>(*row.rss),
                                      row.cpu_ms,{},row.started,{}});
        }
        current_.store(std::make_shared<const MonitorSnapshot>(std::move(next)));
    }

    std::shared_ptr<const MonitorSnapshot> read() const {
        auto value = current_.load();
        if (!value) return {};
        if (!allowed()) {
            current_.compare_exchange_strong(value,{});
            return {};
        }
        return current_.load() == value ? value : nullptr;
    }
};
} // namespace excubitor::backend
