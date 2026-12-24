// Domain: scanner
// startPeriodicTask (src/shared/periodic.ts): runs once right away (or after a delay), then `interval`
// after each run ended, so a slow run never overlaps the next. The interval is read again every time. A
// run's exception goes to `on_error` and the period goes on.
#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <string>
#include <thread>

namespace excubitor::monitor {

struct PeriodicOptions {
    std::function<void()> run;
    std::function<std::chrono::milliseconds()> interval;
    std::function<void(const std::string& error)> on_error;
    std::chrono::milliseconds initial_delay{0};
};

/** Thread-safety: thread-safe (wake()), except start() and stop(), which are the owner's. Reentrancy: run is called without the lock held and may wake(), but never stop(): it waits for that thread. */
class PeriodicTask {
public:
    explicit PeriodicTask(PeriodicOptions options);
    /** stop() */
    ~PeriodicTask();
    PeriodicTask(const PeriodicTask&) = delete;
    PeriodicTask& operator=(const PeriodicTask&) = delete;

    void start();
    /** Runs again now instead of after the interval (or right after the run in progress). */
    void wake();
    /** Waits for the run in progress. */
    void stop();

private:
    PeriodicOptions options_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    bool woken_ = false;
    std::thread thread_;
};

/**
 * mapWithLimit (src/shared/map-limit.ts): calls work(0..count-1) on at most `limit` threads. Every
 * index runs even when another threw; then the first exception is thrown again.
 */
void for_each_limited(std::size_t count, std::size_t limit, const std::function<void(std::size_t)>& work);

} // namespace excubitor::monitor
