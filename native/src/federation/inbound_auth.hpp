// Domain: federation
// Who sends a request from another node (src/federation/peer-auth.ts, security/cr-request-auth.ts,
// nonce-cache.ts). HTTPS monitoring uses an explicitly permitted existing shared mesh token.
#pragma once

#include "backend/http_relay.hpp"
#include "db/shared_database.hpp"
#include "federation/mesh_claims.hpp"
#include "federation/mesh_client.hpp"
#include "federation/mesh_proof.hpp"

#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <variant>

namespace excubitor::federation {

/**
 * createNonceCache: remembers a nonce for `retention_ms`, in memory.
 * Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: calls nothing back.
 */
class NonceCache {
public:
    explicit NonceCache(long long retention_ms) : retention_ms_(retention_ms) {}
    /** false when it was used already. */
    bool remember(const std::string& nonce, long long now_ms);
    std::size_t size() const;

private:
    long long retention_ms_;
    mutable std::mutex mutex_;
    std::map<std::string, long long> seen_;
    long long pruned_at_ = 0;
};

struct Refusal {
    int status = 401;
    std::string error;
};

struct MonitoringSnapshot {
    bool configured = false;
    std::string token;
    std::vector<RemotePeer> peers;
    Json status;
    std::chrono::steady_clock::time_point expires;
};

struct InboundAuthDeps {
    std::function<std::shared_ptr<const MonitoringSnapshot>()> snapshot;
    std::function<long long()> now_ms;
};

/** Safe for several threads. One object for every listener, so that a nonce counts once. */
class InboundAuth {
public:
    explicit InboundAuth(InboundAuthDeps deps);

    /** requireMutualPeer. `https`: the connection itself was TLS. */
    std::variant<Caller, Refusal> authenticate(const backend::HttpRequest& request, bool https, std::size_t max_body = 64 * 1024);

private:
    std::variant<Caller, Refusal> legacy(const backend::HttpRequest& request, const MonitoringSnapshot& snapshot, const SignedRequest& parts,
                                         const std::string& signature, const std::string& path);

    InboundAuthDeps deps_;
    NonceCache legacy_nonces_;
};

} // namespace excubitor::federation
