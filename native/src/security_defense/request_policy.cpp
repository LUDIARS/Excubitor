// Domain: intrusion
// @spec Security defense and daily reporting
#include "security_defense/request_policy.hpp"

#include <algorithm>

namespace excubitor::security_defense {
namespace {

constexpr long long kWindowMs = 60000;
constexpr std::size_t kMostWindows = 10000;

} // namespace

bool RequestPolicy::handles(const std::string& service) const {
    const ServiceLimits* limits = limits_of(service);
    return limits != nullptr && limits->configured;
}

const ServiceLimits* RequestPolicy::limits_of(const std::string& service) const {
    const auto found = std::find_if(config_.services.begin(), config_.services.end(), [&service](const ServiceLimits& limits) { return limits.service == service; });
    return found == config_.services.end() ? nullptr : &*found;
}

std::optional<intrusion::Decision> RequestPolicy::inspect(const intrusion::Access& access) {
    const ServiceLimits* limits = limits_of(access.service);
    if (limits == nullptr) return std::nullopt;
    std::lock_guard lock(mutex_);
    Window* now = window(access);
    if (now == nullptr) return intrusion::Decision{"gateway", "observe", "capacity_exceeded"};
    if (now->until > access.at) return intrusion::Decision{"gateway", "deny", "temporary_limit"};
    if (++now->requests < limits->requests_per_minute) return std::nullopt;
    return flag(*now, access.at, "request_burst", "gateway");
}

std::optional<intrusion::Decision> RequestPolicy::response(const intrusion::Access& access, int status) {
    const ServiceLimits* limits = limits_of(access.service);
    if (limits == nullptr) return std::nullopt;
    std::lock_guard lock(mutex_);
    Window* now = window(access);
    if (now == nullptr) return intrusion::Decision{"upstream", "observe", "capacity_exceeded"};
    if (status == 404 && ++now->missing >= limits->not_found_per_minute) return flag(*now, access.at, "not_found_burst", "upstream");
    const bool sign_in = std::find(limits->auth_paths.begin(), limits->auth_paths.end(), access.path) != limits->auth_paths.end();
    if (sign_in && (status == 401 || status == 403) && ++now->failures >= limits->auth_failures_per_minute) {
        return flag(*now, access.at, "authentication_burst", "upstream");
    }
    return std::nullopt;
}

intrusion::Decision RequestPolicy::flag(Window& window, long long at, const char* reason, const char* source) const {
    if (config_.enforce && window.until <= at) window.until = at + config_.block_seconds * 1000;
    return {source, std::string(source) == "gateway" && config_.enforce ? "deny" : "observe", reason};
}

RequestPolicy::Window* RequestPolicy::window(const intrusion::Access& access) {
    const std::string key = access.service + "\n" + access.client_ip;
    const auto found = windows_.find(key);
    const bool known = found != windows_.end();
    if (known) {
        Window& old = found->second;
        if (old.until > 0 && old.until <= access.at) old = Window{access.at, 0, 0, 0, 0};
        if (access.at >= old.start && access.at - old.start < kWindowMs) return &old;
    }
    // Read before the clean-up, which keeps every window that still refuses.
    const long long until = known ? found->second.until : 0;
    if (windows_.size() >= kMostWindows) {
        std::erase_if(windows_, [&access](const auto& entry) {
            return access.at - entry.second.start >= kWindowMs && entry.second.until <= access.at;
        });
        if (!known && windows_.size() >= kMostWindows) return nullptr;
    }
    return &(windows_[key] = Window{access.at, 0, 0, 0, until});
}

} // namespace excubitor::security_defense
