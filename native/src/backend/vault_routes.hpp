// Domain: http-api
// The routes of the Vault (src/vault/vault-router.ts, src/secrets/agent-router.ts):
//   /api/v1/vault*                the names, classes and bindings of the encrypted environment variables. The value
//                                 of a secret entry goes in and never comes out.
//   POST /api/v1/secrets/resolve  the values bound to a service, for the caller that shows that service's token
#pragma once

#include "backend/api_router.hpp"
#include "chain/http_chains.hpp"
#include "vault/secret_chains.hpp"
#include "vault/vault_inject.hpp"

#include <functional>
#include <string>

namespace excubitor::backend {

struct VaultRoutesDeps {
    vault::SharedVault* vault = nullptr;
    /** On a site PC: the head office's values, and whether the catalog lets a service use those it gave last. */
    vault::VaultSource vault_source;
    std::function<bool(const std::string& service)> cache_allowed;
    security::BrowserAllowlist allowlist;
    /** Whether a registered peer has this id. */
    std::function<bool(const std::string& id)> peer_exists;
    /** masterSecret(); throws when there is none. */
    std::function<std::string()> master_secret;
    /** The shared token from before every service had its own; empty when it is no longer taken. */
    std::string legacy_token;
    std::function<long long()> now_ms;
    /** secrets.resolve as a chain, for a request with `ctx`; null: only the answer at the end. */
    chain::HttpChains* chains = nullptr;
    vault::SecretChains* secret_chains = nullptr;
    std::function<void(const std::string& logger, int level, const std::string& message, const lapilli::Json& fields)> log;
};

void add_vault_routes(ApiRouter& router, const VaultRoutesDeps& deps);

/** allowsVaultVisibilityOrigin: only a page of Excubitor itself may change an entry's class. */
bool allows_visibility_change(const LocalRequest& request, const security::BrowserAllowlist& allowlist);

} // namespace excubitor::backend
