// resolveVaultEnv (src/vault/vault-inject.ts) for the head office: the service's own Vault
// bindings, refusing to start when a bound value is missing. A site that receives its values from
// a source peer is not ported yet (stage 3 brings the federation client); it fails closed.
#pragma once

#include "vault/vault.hpp"

namespace excubitor::vault {

/** Throws std::runtime_error with Node's messages. */
Json resolve_vault_env(const std::string& code, Vault& vault);

} // namespace excubitor::vault
