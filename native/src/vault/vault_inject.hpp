// Domain: secrets
// resolveVaultEnv (src/vault/vault-inject.ts): the Vault values a service is started with. A service bound
// here gets its own values, refusing to start when one is missing. On a site PC, where the Vault names the
// head office as its source, `source` gets them from there (vault/vault_source.hpp).
#pragma once

#include "vault/vault.hpp"

#include <functional>
#include <string>

namespace excubitor::vault {

/** The values from the node `peer_id`; `cache_allowed` is the catalog's vault_cache_fallback. Throws when the service must not start. */
using VaultSource = std::function<Json(SharedVault& vault, const std::string& code, bool cache_allowed, const std::string& peer_id)>;

/** Where the values of a service are: its own, or only the peer to ask. */
struct VaultLookup {
    Json env = Json::object();
    std::optional<std::string> source_peer_id;
};
/** Throws std::runtime_error with Node's messages. */
VaultLookup look_up(const std::string& code, Vault& vault);

/** `source` is called without the Vault in use, since it may wait for the network. */
Json resolve_vault_env(const std::string& code, bool cache_allowed, SharedVault& vault, const VaultSource& source);

} // namespace excubitor::vault
