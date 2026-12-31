// Domain: http-api
#include "backend/retention_loop.hpp"

#include <chrono>
#include <exception>
#include <utility>

namespace excubitor::backend {

RetentionLoop::RetentionLoop(RetentionLoopDeps deps) : deps_(std::move(deps)) {}

RetentionLoop::~RetentionLoop() { stop(); }

std::int64_t RetentionLoop::tick() {
    try {
        last_good_ = deps_.load();
    } catch (const std::exception& error) {
        deps_.log(40, "retention settings unavailable; keeping the last good ones", error.what());
    }
    const db::RetentionConfig config = last_good_.value_or(db::RetentionConfig{});
    if (config.enabled) {
        try {
            const auto deleted = deps_.sweep(config);
            if (deleted > 0) deps_.log(30, "retention sweep", std::to_string(deleted));
        } catch (const std::exception& error) {
            deps_.log(40, "retention sweep failed", error.what());
        }
    }
    return db::retention_interval_ms(config);
}

void RetentionLoop::start() {
    if (thread_.joinable()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = false;
    }
    thread_ = std::thread([this] {
        for (;;) {
            const auto delay = tick();
            std::unique_lock<std::mutex> lock(mutex_);
            if (wake_.wait_for(lock, std::chrono::milliseconds(delay), [this] { return stopping_; })) return;
        }
    });
}

void RetentionLoop::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopping_ = true;
    }
    wake_.notify_all();
    if (thread_.joinable()) thread_.join();
}

} // namespace excubitor::backend
