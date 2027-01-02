// Domain: update
#include "daily/discord_queue.hpp"

namespace excubitor::daily {

void DiscordQueue::post(std::string message) {
    constexpr std::size_t kMaxWaiting = 100;
    std::lock_guard lock(mutex_);
    if (stopped_ || waiting_.size() >= kMaxWaiting) return;
    waiting_.push_back(std::move(message));
    if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
    wake_.notify_one();
}

void DiscordQueue::stop() {
    std::thread worker;
    {
        std::lock_guard lock(mutex_);
        stopped_ = true;
        waiting_.clear();
        worker = std::move(thread_);
    }
    wake_.notify_all();
    if (worker.joinable()) worker.join();
}

void DiscordQueue::run() {
    std::unique_lock lock(mutex_);
    while (true) {
        wake_.wait(lock, [this] { return stopped_ || !waiting_.empty(); });
        if (stopped_) return;
        const std::string message = std::move(waiting_.front());
        waiting_.pop_front();
        lock.unlock();
        std::optional<DiscordConfig> config;
        try {
            config = deps_.config();
        } catch (const std::exception&) {
            // An unreadable config must not hold anything up.
        }
        try {
            if (config && config->enabled) send_discord_webhook(config->webhook_url, message, deps_.fetch);
        } catch (const std::exception& error) {
            deps_.failed(error.what());
        }
        lock.lock();
    }
}

} // namespace excubitor::daily
