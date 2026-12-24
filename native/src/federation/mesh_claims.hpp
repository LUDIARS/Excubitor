// Domain: federation
// What Cernere says about the workload behind a request (src/federation/security/claims.ts, grants.ts):
// checked on every use, never remembered.
#pragma once

#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::federation {

using lapilli::Json;

struct MeshGrant {
    std::string action;
    std::string resource;
    std::vector<std::string> keys;
};

struct WorkloadClaims {
    std::string subject;
    std::string audience;
    long long expires_at = 0;
    /** The Ed25519 key the request must be signed with (PEM). */
    std::string public_key;
    std::vector<MeshGrant> grants;
};

/** validateWorkloadClaims. Throws MeshError. */
WorkloadClaims validate_claims(const Json& claims, const std::string& audience, const std::string& subject, long long now_ms);

/** FederationCaller: the node a request was authenticated as. */
struct Caller {
    std::string peer_id;
    std::string peer_name;
    /** legacy-monitor or cr-v1 */
    std::string auth_mode;
    std::optional<std::string> subject;
    std::optional<std::string> audience;
    long long expires_at = 0;
    std::vector<MeshGrant> grants;
    /**
     * cr-v1: asks Cernere again with the token the request came with (a queued request does so right before it runs).
     * Throws when the peer was taken out or the token is no longer good. Never stored.
     */
    std::function<Caller()> reauthorize = {};

    /** permitsMeshAction: the shared token opens monitoring only. */
    [[nodiscard]] bool permits(const std::string& action, const std::string& resource, long long now_ms) const;
    /** vaultKeysFor: the names this caller may read of a service. */
    [[nodiscard]] std::vector<std::string> vault_keys(const std::string& service, long long now_ms) const;
    /** monitor on this very node */
    [[nodiscard]] bool may_monitor(long long now_ms) const { return permits("monitor", "node:" + audience.value_or("undefined"), now_ms); }
};

} // namespace excubitor::federation
