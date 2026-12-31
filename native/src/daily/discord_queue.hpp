// Domain: update
// Discord messages sent one after the other from a thread of their own, so that nobody waits for the webhook.
// The address is read from config.enc for each message; switched off or missing, nothing is sent.
#pragma once

#include "daily/daily_scheduler.hpp"

#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace excubitor::daily {

/** Thread-safety: thread-safe, except stop(), which is the owner's. Reentrancy: Deps is called without the lock held and may post(), but never stop(): it waits for that thread. */
class DiscordQueue {
public:
    struct Deps {
        /** May throw: the message is dropped then. */
        std::function<std::optional<DiscordConfig>()> config;
        std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
        std::function<void(const std::string& error)> failed;
    };
    explicit DiscordQueue(Deps deps) : deps_(std::move(deps)) {}
    DiscordQueue(const DiscordQueue&) = delete;
    DiscordQueue& operator=(const DiscordQueue&) = delete;
    ~DiscordQueue() { stop(); }

    void post(std::string message);
    /** Drops what has not been sent and waits for the message on its way. */
    void stop();

private:
    void run();

    Deps deps_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<std::string> waiting_;
    bool stopped_ = false;
    std::thread thread_;
};

} // namespace excubitor::daily
