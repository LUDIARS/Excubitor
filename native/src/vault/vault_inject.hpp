// Domain: secrets
// resolveVaultEnv (src/vault/vault-inject.ts): the Vault values a service is started with. A service bound
// here gets its own values, refusing to start when one is missing. On a site PC, where the Vault names the
// head office as its source, `source` gets them from there (vault/vault_source.hpp).
#pragma once

#include "vault/vault.hpp"

#include <functional>
#include <stdexcept>
#include <string>

namespace excubitor::vault {

/** The Vault answered, but a value the service needs is not set in it: asking again changes nothing. */
class MissingValuesError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** What a head office gave, or what it gave last. */
struct SourcedEnv {
    Json env = Json::object();
    bool from_cache = false;
};
/** The values from the node `peer_id`; `cache_allowed` is the catalog's vault_cache_fallback. Throws when the service must not start. */
using VaultSource = std::function<SourcedEnv(SharedVault& vault, const std::string& code, bool cache_allowed, const std::string& peer_id)>;

/** Where the values of a service are: its own, or only the peer to ask. */
struct VaultLookup {
    Json env = Json::object();
    std::optional<std::string> source_peer_id;
};
/** Throws MissingValuesError with Node's message. */
VaultLookup look_up(const std::string& code, Vault& vault);

/** `source` is called without the Vault in use, since it may wait for the network. */
Json resolve_vault_env(const std::string& code, bool cache_allowed, SharedVault& vault, const VaultSource& source);

} // namespace excubitor::vault
