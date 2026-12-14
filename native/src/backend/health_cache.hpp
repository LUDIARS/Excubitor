// Stage 4a: /health of excubitor-backend.exe. Answered from memory only (SPEC-EX-HEALTH-CACHE-ONLY):
// a background poll of the Node child's /health fills the cache, and the request path only reads it.
// The answer is the Node body with this process's pid and instance token, so the supervisor's
// identity check (pid + token) names the exe it started; `node_pid` tells the child apart.
// Until the child has answered once, and after `failure_limit` failed polls in a row, the answer is
// 503 so the supervisor waits for readiness or counts a failed health check.
#pragma once

#include <lapilli/json.hpp>

#include <mutex>
#include <optional>
#include <string>

namespace excubitor::backend {

struct HealthAnswer {
    int status = 503;
    std::string body;
};

class HealthCache {
public:
    HealthCache(long long self_pid, std::optional<std::string> instance_token, int failure_limit = 3);

    /** One poll's outcome: the child's /health JSON body, or nullopt when it did not answer 2xx JSON. */
    void record(const std::optional<lapilli::Json>& node_body, long long node_pid);
    [[nodiscard]] HealthAnswer answer() const;

private:
    long long self_pid_;
    std::optional<std::string> token_;
    int failure_limit_;
    mutable std::mutex mutex_;
    std::optional<lapilli::Json> body_;
    long long node_pid_ = 0;
    int failures_ = 0;
};

} // namespace excubitor::backend
