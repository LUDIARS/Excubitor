// Domain: federation
// @spec federation-mesh — 
#include "operations/permits.hpp"

#include <algorithm>
#include <stdexcept>

namespace excubitor::operations {
namespace {

constexpr std::size_t kMostWaiting = 1000;

} // namespace

void Permits::hold(const std::string& id, long long expires_at, std::function<bool()> authorize, long long now_ms) {
    std::lock_guard lock(mutex_);
    std::erase_if(permits_, [now_ms](const auto& entry) { return entry.second.expires_at <= now_ms; });
    if (permits_.size() >= kMostWaiting) throw std::runtime_error("operation_permit_capacity");
    permits_[id] = {expires_at, std::move(authorize)};
}

Denial Permits::consume(const std::string& id, const std::function<Denial()>& reacquire, long long now_ms) {
    std::optional<Permit> permit;
    {
        std::lock_guard lock(mutex_);
        if (const auto found = permits_.find(id); found != permits_.end()) {
            permit = std::move(found->second);
            permits_.erase(found);
        }
    }
    if (!permit || permit->expires_at <= now_ms) {
        try {
            return reacquire();
        } catch (const std::exception& error) {
            return "reauthorization_failed: " + std::string(error.what());
        }
    }
    try {
        return permit->authorize() ? Denial{} : Denial("authorization_revoked");
    } catch (const std::exception&) {
        return "authorization_check_failed";  // nobody could say yes
    }
}

void Permits::clear() {
    std::lock_guard lock(mutex_);
    permits_.clear();
}

void Approvals::record(const std::string& peer_id, const ApprovedScope& approved, long long now_ms) {
    constexpr long long kLifetimeMs = 24LL * 60 * 60 * 1000;
    std::lock_guard lock(mutex_);
    approvals_.remove_if([&](const Approval& entry) {
        return entry.expires_at <= now_ms || (entry.peer_id == peer_id && entry.approved.operation_id == approved.operation_id);
    });
    if (approvals_.size() >= kMostWaiting) approvals_.pop_front();
    approvals_.push_back({peer_id, approved, now_ms + kLifetimeMs});
}

bool Approvals::take(const std::string& peer_id, const ApprovedScope& requested, long long now_ms) {
    std::lock_guard lock(mutex_);
    const auto found = std::find_if(approvals_.begin(), approvals_.end(), [&](const Approval& entry) {
        return entry.peer_id == peer_id && entry.expires_at > now_ms && entry.approved == requested;
    });
    if (found == approvals_.end()) return false;
    approvals_.erase(found);
    return true;
}

void SiteTokens::hold(const std::string& operation_id, const std::string& token) {
    std::lock_guard lock(mutex_);
    tokens_[operation_id] = token;
}

std::optional<std::string> SiteTokens::take(const std::string& operation_id) {
    std::lock_guard lock(mutex_);
    const auto found = tokens_.find(operation_id);
    if (found == tokens_.end()) return std::nullopt;
    std::string token = std::move(found->second);
    tokens_.erase(found);
    return token;
}

} // namespace excubitor::operations
