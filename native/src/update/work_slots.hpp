// Domain: update
// @spec サービスの作業チェーン / 更新と配備
// What may run side by side on this site: two operations on the same service or the same checkout never do, Excubitor's own
// runs alone, and no more than a few at all. Builds are counted apart, since each fills the machine.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <set>
#include <string>

namespace excubitor::update {

/** What one operation keeps the others from. */
struct Occupancy {
    /** "service:<code>", "checkout:<folder>" */
    std::set<std::string> keys;
    /** Nothing else runs beside it. */
    bool alone = false;
};

/** Thread-safety: thread-safe. Reentrancy: `freed` is called without the lock held. */
class WorkSlots {
public:
    /** Gives the place back when it goes; the WorkSlots outlives it. */
    using Lease = std::shared_ptr<void>;

    explicit WorkSlots(std::size_t operations = 4, std::size_t builds = 2) : operations_(operations), builds_(builds) {}
    WorkSlots(const WorkSlots&) = delete;
    WorkSlots& operator=(const WorkSlots&) = delete;

    /** Null: something in its way runs, or too many do. */
    [[nodiscard]] Lease take(const Occupancy& wanted);
    /** take() would give a place now. */
    [[nodiscard]] bool has_room(const Occupancy& wanted) const;
    /** Waits for one of the builds' places. Null once `stopping`. */
    [[nodiscard]] Lease build(const std::atomic<bool>* stopping = nullptr);
    /** Called after each place that was given back. Once, before the first take(). */
    void on_freed(std::function<void()> freed) { freed_ = std::move(freed); }

private:
    /** The lock is held. */
    [[nodiscard]] bool fits(const Occupancy& wanted) const;
    void give_back(const Occupancy& held);

    const std::size_t operations_;
    const std::size_t builds_;
    mutable std::mutex mutex_;
    std::condition_variable build_freed_;
    std::set<std::string> keys_;
    std::size_t running_ = 0;
    std::size_t building_ = 0;
    bool alone_ = false;
    std::function<void()> freed_ = [] {};
};

} // namespace excubitor::update
