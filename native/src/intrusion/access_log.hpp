// Domain: intrusion
// The two records of what comes in from outside (src/intrusion/evidence-log.ts, user-access-log.ts, user-access-metadata.ts,
// user-access-writer.ts), one Vestigium line each: every request with what was decided, and the first request of a visit. No
// address, path or header value is written, only hashes that change every day.
#pragma once

#include "common/recent_map.hpp"
#include "intrusion/detection.hpp"

#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::intrusion {

/** <logs>/excubitor-intrusion/<UTC day>.jsonl */
class EvidenceLog {
public:
    /** Makes the folder. Throws. */
    explicit EvidenceLog(const std::string& logs_root);
    /** Throws when the line cannot be written. */
    void write(const Access& access, int status, const Decision& decision) const;

private:
    std::string folder_;
};

struct Visitor {
    std::optional<std::string> cf_ray;
    std::string user_agent;
    std::string accept_language;
};
/** From the headers as text; control characters taken out, cut to length. */
Visitor visitor_of(const std::string& cf_ray, const std::string& user_agent, const std::string& accept_language);

/**
 * <logs>/excubitor-user-access-<service>/<UTC day>.jsonl: once per service and visitor, and again after 30 quiet minutes.
 * Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: write and warn are called with the lock held and must not call back.
 */
class UserAccessLog {
public:
    /** Writes a text into a service's folder; throws when it cannot. */
    using Write = std::function<void(const std::string& service, const std::string& day, const std::string& line)>;
    UserAccessLog(Write write, std::function<void(const std::string& message)> warn) : write_(std::move(write)), warn_(std::move(warn)) {}

    /** healthy or failed */
    [[nodiscard]] std::string status() const;
    void record(const Access& access, const Visitor& visitor);

private:
    Write write_;
    std::function<void(const std::string& message)> warn_;
    mutable std::mutex mutex_;
    /** When each was last seen. */
    RecentMap<long long> visits_;
    bool failed_ = false;
};
UserAccessLog::Write write_under(const std::string& logs_root);

} // namespace excubitor::intrusion
