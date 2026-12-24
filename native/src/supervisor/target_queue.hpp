// Domain: local-control
// target-queue.ts for threads: operations on one target run one at a time in submission order;
// different targets run independently. run() blocks the calling thread until its turn and the
// operation have finished, and rethrows what the operation threw.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>

namespace excubitor::supervisor {

/** Thread-safety: thread-safe (one operation a target at a time, in the order asked). Reentrancy: an operation must not run() on its own target or drain(). */
class TargetQueue {
public:
    template <typename Operation>
    auto run(const std::string& target, Operation&& operation) -> decltype(operation()) {
        Turn turn(*this, target);
        return operation();
    }

    /** Blocks until no target has a running or waiting operation. */
    void drain();

    /** Waits at most `timeout`; false when operations are still pending. */
    template <typename Duration>
    bool drain_for(Duration timeout) {
        std::unique_lock lock(mutex_);
        return changed_.wait_for(lock, timeout, [this] { return lanes_.empty(); });
    }

private:
    struct Lane {
        std::uint64_t next_ticket = 0;
        std::uint64_t serving = 0;
    };

    /** Holds one target's turn for the lifetime of the object. */
    class Turn {
    public:
        Turn(TargetQueue& queue, const std::string& target);
        Turn(const Turn&) = delete;
        Turn& operator=(const Turn&) = delete;
        ~Turn();

    private:
        TargetQueue& queue_;
        std::string target_;
    };

    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::string, Lane> lanes_;
};

} // namespace excubitor::supervisor
