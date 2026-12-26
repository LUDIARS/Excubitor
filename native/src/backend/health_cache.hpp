// Domain: http-api
// /health of excubitor-backend.exe, answered from memory only (SPEC-EX-HEALTH-CACHE-ONLY). Stage 5a-3:
// every field is this process's own (version, pid, instance token, boot modes, start time); the Node
// child only decides readiness. The fields of the Node backend's /health come first in its order,
// then the exe's own:
//   node_pid         the Node child (null before it started)
//   node_ready       the child answered /health lately
//   node_checked_at  when the background poll last looked (ISO), so a reader from outside can tell a
//                    stuck watcher from a healthy one (duet-ops-requirements.md #10)
//   monitor_checked_at  when the last whole health round ended (ISO; null before the first one)
// Until the child has answered once, and after `failure_limit` failed polls in a row, the answer is
// 503 with ok=false and error=node_backend_not_ready: the routes still in Node do not work then, and
// the supervisor waits for readiness or counts a failed health check. That ends with stage 7.
//
// /api/health (AIFormat RULE_SRE §2) is the same state with {ok, service, version} alone: nothing in it
// is for this process's supervisor only.
#pragma once

#include "backend/boot_mode.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::backend {

struct HealthAnswer {
    int status = 503;
    std::string body;
};

/** What does not change while the process runs. */
struct HealthIdentity {
    long long pid = 0;
    std::optional<std::string> instance_token;
    BootMode mode;
    /** Date#toISOString() of the start. */
    std::string started_at;
    /** The supervisor that started it compares the SHA-256 of the token: that is told in place of the token. */
    bool instance_digest_only = false;
};

/** Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: calls nothing back. */
class HealthCache {
public:
    /** `now_iso` stamps each poll. */
    HealthCache(HealthIdentity identity, std::function<std::string()> now_iso, int failure_limit = 3);

    /** The runtime version, once resolved ("unknown" before, as selfReportedVersion() answers). */
    void set_version(const std::string& version);
    /** One poll's outcome: whether the child answered /health. */
    void record(bool node_answered, long long node_pid);
    /** A health round ended at this time (ISO). */
    void set_monitor_checked_at(const std::string& time);
    [[nodiscard]] HealthAnswer answer() const;
    /** /api/health: ok, service and version, with the status of answer(). */
    [[nodiscard]] HealthAnswer liveness() const;

private:
    HealthIdentity identity_;
    std::function<std::string()> now_iso_;
    int failure_limit_;
    mutable std::mutex mutex_;
    std::string version_ = "unknown";
    bool ready_ = false;
    long long node_pid_ = 0;
    int failures_ = 0;
    std::optional<std::string> checked_at_;
    std::optional<std::string> monitor_checked_at_;
};

} // namespace excubitor::backend
