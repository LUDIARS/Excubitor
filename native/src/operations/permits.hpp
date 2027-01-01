// Domain: federation
// What this process remembers of requests and never writes down (src/federation/security/operation-permits.ts,
// operations/outbound-approvals.ts, concordia-site.ts):
//   Permits         a queued request's right to run, asked for again right before it runs
//   Approvals       the requests this node's administrator sent to a peer: only these get a new token later, once
//   SiteTokens      Concordia's token for a site, between accepting the request and running it
// A restart loses them all; the request then fails with a reason instead of running unchecked.
#pragma once

#include "operations/request.hpp"

#include <functional>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::operations {

/** Why something may not run; unset when it may. */
using Denial = std::optional<std::string>;

/** Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: calls nothing back. */
class Permits {
public:
    /** Throws std::runtime_error("operation_permit_capacity") when too many are waiting. */
    void hold(const std::string& id, long long expires_at, std::function<bool()> authorize, long long now_ms);
    /** Once: asks the held permit, or `reacquire` when it expired or was lost. */
    Denial consume(const std::string& id, const std::function<Denial()>& reacquire, long long now_ms);
    void clear();

private:
    struct Permit {
        long long expires_at = 0;
        std::function<bool()> authorize;
    };
    std::mutex mutex_;
    std::map<std::string, Permit> permits_;
};

/** One request to a peer, by everything that must stay the same. */
struct ApprovedScope {
    std::string operation_id;
    Scope scope;
    /** SHA-256 of the body that was sent. */
    std::string request_digest;

    bool operator==(const ApprovedScope&) const = default;
};

/** Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: calls nothing back. */
class Approvals {
public:
    void record(const std::string& peer_id, const ApprovedScope& approved, long long now_ms);
    /** True once for exactly what was recorded for this peer in the last 24 hours. */
    bool take(const std::string& peer_id, const ApprovedScope& requested, long long now_ms);

private:
    struct Approval {
        std::string peer_id;
        ApprovedScope approved;
        long long expires_at = 0;
    };
    std::mutex mutex_;
    std::list<Approval> approvals_;
};

/** Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: calls nothing back. */
class SiteTokens {
public:
    void hold(const std::string& operation_id, const std::string& token);
    std::optional<std::string> take(const std::string& operation_id);

private:
    std::mutex mutex_;
    std::map<std::string, std::string> tokens_;
};

} // namespace excubitor::operations
