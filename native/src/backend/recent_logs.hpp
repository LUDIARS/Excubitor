// Domain: http-api
#pragma once
#include "backend/http_relay.hpp"
#include "log/live_tail.hpp"
#include "log/vestigium_time.hpp"
#include <memory>

namespace excubitor::backend {

// A single local permission scope and tail owner. The trusted owner polls,
// HTTP only reads. Revocation permanently detaches the whole generation.
class RecentLogs {
    mutable std::mutex mutex_;
    const std::set<std::string> allowed_;
    const bool cross_service_;
    std::map<std::string,log::LiveTail> tails_;
    std::set<std::string> ready_;
    std::unique_ptr<log::Ring> ring_;
public:
    explicit RecentLogs(std::set<std::string> allowed, bool cross_service = false)
        : allowed_(std::move(allowed)), cross_service_(cross_service),
          ring_(std::make_unique<log::Ring>(allowed_)) {
        for (const auto& code:allowed_) tails_.try_emplace(code,code,true);
    }
    bool poll(int root, const std::string& code, std::chrono::sys_time<std::chrono::milliseconds> now) {
        std::lock_guard lock(mutex_);
        if (!ring_ || !allowed_.contains(code)) return false;
        ready_.erase(code);
        if (!tails_.at(code).poll(root,allowed_,now,*ring_)) return false;
        ready_.insert(code);
        return true;
    }
    void revoke() {
        std::lock_guard lock(mutex_);
        ready_.clear();
        tails_.clear();
        ring_.reset();
    }
    std::optional<LocalResponse> read(const LocalRequest& request) const;
};
} // namespace excubitor::backend
