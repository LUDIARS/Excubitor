// Domain: scanner
#include "monitor/periodic.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <vector>

namespace excubitor::monitor {

PeriodicTask::PeriodicTask(PeriodicOptions options) : options_(std::move(options)) {}

PeriodicTask::~PeriodicTask() { stop(); }

void PeriodicTask::start() {
    if (thread_.joinable()) return;
    thread_ = std::thread([this] {
        std::chrono::milliseconds delay = options_.initial_delay;
        std::unique_lock lock(mutex_);
        while (true) {
            wake_.wait_for(lock, std::max(delay, std::chrono::milliseconds(0)), [this] { return stopping_ || woken_; });
            if (stopping_) return;
            woken_ = false;
            lock.unlock();
            try {
                options_.run();
            } catch (const std::exception& error) {
                options_.on_error(error.what());
            }
            delay = options_.interval();
            lock.lock();
        }
    });
}

void PeriodicTask::wake() {
    {
        std::lock_guard lock(mutex_);
        woken_ = true;
    }
    wake_.notify_all();
}

void PeriodicTask::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void for_each_limited(std::size_t count, std::size_t limit, const std::function<void(std::size_t)>& work) {
    std::atomic<std::size_t> next{0};
    std::mutex mutex;
    std::exception_ptr failure;
    const auto worker = [&] {
        for (std::size_t index = next++; index < count; index = next++) {
            try {
                work(index);
            } catch (...) {
                std::lock_guard lock(mutex);
                if (!failure) failure = std::current_exception();
            }
        }
    };
    std::vector<std::thread> threads;
    const std::size_t extra = std::min(std::max<std::size_t>(limit, 1), count);
    for (std::size_t i = 1; i < extra; ++i) threads.emplace_back(worker);
    worker();
    for (std::thread& thread : threads) thread.join();
    if (failure) std::rethrow_exception(failure);
}

} // namespace excubitor::monitor
