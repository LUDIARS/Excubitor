// Domain: http-api
#pragma once
#include "backend/observation_owner.hpp"
#include "backend/process_samples.hpp"
#include "memory/observation.hpp"
#include <functional>
#include <mutex>

namespace excubitor::backend {

// Caller supplies both clock and observations. No OS source or default scheduler.
struct HostReading {
    std::optional<memory::Bytes> total, free;
    std::optional<unsigned> cores;
    std::optional<memory::CpuTicks> before, after;
};

class HostCollector {
public:
    using Clock = std::function<memory::Millis()>;
    using Source = std::function<HostReading(memory::Millis separation)>;
    enum class Result { skipped, stored, failed };
    enum class Store { existing, fixture };
    explicit HostCollector(const std::string& root, Store store = Store::existing);
    const std::string& path() const { return path_; }
    // Pass the validated memory_monitor object on each invocation.
    Result poll(const lapilli::Json& monitor, const Clock& clock, const Source& sample,
                const ProcessBatch* processes = nullptr);
    // Drains any current poll. Destroy to release ownership before restarting.
    void stop();
private:
    ObservationOwner owner_{ObservationOwner::Mode::isolated_native};
    BackendLease lease_;
    const Store store_;
    std::string path_;
    std::mutex mutex_;
    bool stopped_ = false;
    memory::Millis next_ = 0;
    CpuMarks marks_;
};
} // namespace excubitor::backend
