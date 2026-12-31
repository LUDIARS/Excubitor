// Domain: secrets
// The Vault values of a site PC (src/vault/vault-inject.ts, vault-fallback.ts, vault-fallback-notify.ts): the
// head office gives them on every start. While it cannot be reached, the values it gave last are used, if the
// catalog lets the service; when it refuses, they are thrown away. A site's own overrides come on top and never
// make up for a refusal.
#pragma once

#include "federation/mesh_client.hpp"
#include "vault/vault_inject.hpp"

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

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

/** The head office gave no values and those it gave last are not to be used. */
class SourceError : public std::runtime_error {
public:
    /** Not reached, and nothing kept that may be used. */
    static constexpr std::string_view kUnavailable = "source-unavailable";
    static constexpr std::string_view kRevoked = "source-revoked";
    /** An answer that is none of the known ones. */
    static constexpr std::string_view kRejected = "source-rejected";
    /** The Vault names a node that is not registered or not enabled. */
    static constexpr std::string_view kPeerUnavailable = "source-peer-unavailable";

    SourceError(std::string_view why, const std::string& message, bool cache_dropped = false) : std::runtime_error(message), kind(why), dropped(cache_dropped) {}
    std::string kind;
    /** What was kept is gone. */
    bool dropped = false;
};

/** Throws MissingValuesError or SourceError: the service must not start. */
SourcedEnv fetch_from_source(const VaultSourceDeps& deps, SharedVault& vault, const std::string& code, bool cache_allowed, const std::string& peer_id);

/** classifyVaultFetchFailure: transient, revoked, unbound or rejected. */
std::string classify_fetch_failure(const std::optional<int>& status, const std::optional<std::string>& error);

} // namespace excubitor::vault
