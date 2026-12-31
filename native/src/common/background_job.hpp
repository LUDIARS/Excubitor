// Domain: shared-primitives
// One piece of work off the request's thread, at most one at a time: a route answers from what it has
// and lets the job bring the next copy. stop() asks the running job to end and waits for it.
#pragma once

#include <atomic>
#include <functional>
#include <mutex>
#include <thread>

namespace excubitor {

/** Thread-safety: thread-safe. Reentrancy: never start() or stop() from `work`, they wait for it. */
class BackgroundJob {
public:
    BackgroundJob() = default;
    BackgroundJob(const BackgroundJob&) = delete;
    BackgroundJob& operator=(const BackgroundJob&) = delete;
    ~BackgroundJob() { stop(); }

    /** false when one is running already (or after stop()). `work` must not throw. */
    bool start(std::function<void(const std::atomic<bool>& cancel)> work) {
        std::lock_guard lock(mutex_);
        if (running_ || cancel_) return false;
        if (thread_.joinable()) thread_.join();
        running_ = true;
        thread_ = std::thread([this, work = std::move(work)] {
            work(cancel_);
            running_ = false;
        });
        return true;
    }

    [[nodiscard]] bool running() const { return running_; }

    void stop() {
        cancel_ = true;
        std::lock_guard lock(mutex_);
        if (thread_.joinable()) thread_.join();
    }

private:
    std::mutex mutex_;
    std::atomic<bool> cancel_{false};
    std::atomic<bool> running_{false};
    std::thread thread_;
};

} // namespace excubitor
