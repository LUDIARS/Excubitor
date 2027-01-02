// Domain: mcp-server
#include "remote_mcp/pending.hpp"

#include "remote_mcp/token_store.hpp"

#include <algorithm>
#include <utility>

namespace excubitor::remote_mcp {

RateLimiter::RateLimiter(const RateLimits& limits, Clock now_ms)
    : limits_{{"read", limits.read}, {"control", limits.control}, {"spawn", limits.spawn}, {"oauth", limits.oauth}}, now_ms_(std::move(now_ms)) {}

bool RateLimiter::take(const std::string& kind) {
    const std::lock_guard lock(mutex_);
    const long long now = now_ms_();
    const auto [at, added] = windows_.try_emplace(kind);
    Window& window = at->second;
    if (added || now - window.started >= 60'000) {
        window = {now, 1};
        return true;
    }
    if (window.count >= limits_.at(kind)) return false;
    ++window.count;
    return true;
}

template <class T>
std::string OnceStore<T>::put(T value) {
    const std::lock_guard lock(mutex_);
    const long long now = now_ms_();
    entries_.remove_if([now](const Entry& entry) { return entry.until < now; });
    while (entries_.size() >= most_) entries_.pop_front();
    entries_.push_back(Entry{random_token(prefix_, bytes_), std::move(value), now + ttl_ms_});
    return entries_.back().name;
}

template <class T>
std::optional<T> OnceStore<T>::take(const std::string& name) {
    const std::lock_guard lock(mutex_);
    const auto found = std::find_if(entries_.begin(), entries_.end(), [&name](const Entry& entry) { return entry.name == name; });
    if (found == entries_.end()) return std::nullopt;
    Entry entry = std::move(*found);
    entries_.erase(found);
    if (entry.until < now_ms_()) return std::nullopt;
    return std::move(entry.value);
}

template class OnceStore<Confirmed>;
template class OnceStore<Consent>;
template class OnceStore<LoginAttempt>;

} // namespace excubitor::remote_mcp
