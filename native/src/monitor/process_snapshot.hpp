// Domain: scanner
// The process list everything here shares (src/process-snapshot/): one loop reads the OS every minute,
// readers take the last good copy. A copy older than 150 s counts as unavailable.
#pragma once

#include "monitor/process_table.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::monitor {

inline constexpr long long kProcessSnapshotIntervalMs = 60000;
inline constexpr long long kProcessSnapshotMaxAgeMs = 150000;

struct ProcessSnapshot {
    long long sampled_at = 0;
    std::vector<ProcEntry> processes;
};
using ProcessSnapshotPtr = std::shared_ptr<const ProcessSnapshot>;

/** Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: now_ms is called with the lock held and must not call back. */
class ProcessSnapshotStore {
public:
    explicit ProcessSnapshotStore(std::function<long long()> now_ms) : now_ms_(std::move(now_ms)) {}

    ProcessSnapshotPtr publish(std::vector<ProcEntry> processes);
    /** Null when there is none yet or it is too old. */
    [[nodiscard]] ProcessSnapshotPtr fresh() const;

private:
    std::function<long long()> now_ms_;
    mutable std::mutex mutex_;
    ProcessSnapshotPtr current_;
};

/** The names of a snapshot by pid (processes without one left out). */
std::map<long long, std::string> process_names_of(const ProcessSnapshot& snapshot);

/** GET /api/v1/processes/snapshot's body. */
lapilli::Json process_snapshot_json(const ProcessSnapshot& snapshot);
/** The same list as Node's store takes it (publishProcessSnapshot's ProcEntry[]), for the push to Node. */
lapilli::Json process_snapshot_push_json(const ProcessSnapshot& snapshot);

} // namespace excubitor::monitor
