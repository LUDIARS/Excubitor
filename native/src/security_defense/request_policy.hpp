// Domain: intrusion
// @spec Security defense and daily reporting
// How often one address may ask one service, be refused a sign-in there or ask for what is not there (src/security-defense/
// request-policy.ts). Only in the enforcing mode is anything refused, and then for a short while.
#pragma once

#include "intrusion/detection.hpp"
#include "security_defense/config.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace excubitor::security_defense {

/** Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: calls nothing back. */
class RequestPolicy {
public:
    explicit RequestPolicy(const Config& config) : config_(config) {}

    /** The service has limits of its own in the settings: the general ones do not count for it. */
    [[nodiscard]] bool handles(const std::string& service) const;
    std::optional<intrusion::Decision> inspect(const intrusion::Access& access);
    std::optional<intrusion::Decision> response(const intrusion::Access& access, int status);

private:
    struct Window {
        long long start = 0;
        long long requests = 0;
        long long failures = 0;
        long long missing = 0;
        /** Refused until then. */
        long long until = 0;
    };
    [[nodiscard]] const ServiceLimits* limits_of(const std::string& service) const;
    /** Null when there are too many addresses to keep count of. */
    Window* window(const intrusion::Access& access);
    intrusion::Decision flag(Window& window, long long at, const char* reason, const char* source) const;

    Config config_;
    std::mutex mutex_;
    std::unordered_map<std::string, Window> windows_;
};

} // namespace excubitor::security_defense
