// Domain: secrets
// The Vault values of a site PC (src/vault/vault-inject.ts, vault-fallback.ts, vault-fallback-notify.ts): the
// head office gives them on every start. While it cannot be reached, the values it gave last are used, if the
// catalog lets the service; when it refuses, they are thrown away. A site's own overrides come on top and never
// make up for a refusal.
#pragma once

#include "federation/mesh_client.hpp"
#include "vault/vault.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::vault {

struct VaultSourceDeps {
    federation::PeerStore* peers = nullptr;
    std::function<federation::PeerCallResult(const federation::RemotePeer& peer, const std::string& service)> fetch;
    std::function<long long()> now_ms;
    /** Tells a person on Discord; must not throw. */
    std::function<void(const std::string& message)> notify;
    /** excubitor.vault.inject / excubitor.vault.fallback; never a value or a name of one. */
    std::function<void(const std::string& logger, int level, const std::string& message, const Json& fields)> log;
};

/** Throws std::runtime_error with the reason the service must not start. */
Json fetch_from_source(const VaultSourceDeps& deps, SharedVault& vault, const std::string& code, bool cache_allowed, const std::string& peer_id);

/** classifyVaultFetchFailure: transient, revoked, unbound or rejected. */
std::string classify_fetch_failure(const std::optional<int>& status, const std::optional<std::string>& error);

} // namespace excubitor::vault
