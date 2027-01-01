// Domain: local-control
// What a service would be started with, worked out from the catalog, config.enc and the Vault: the
// environment (resolveInjectEnv) and the Infisical entry its required keys come from. config.enc and the
// Vault are read afresh each time. The supervisor starts services with it; the backend's preflight asks it.
#pragma once

#include "common/env.hpp"
#include "secrets/master_key.hpp"
#include "vault/vault_inject.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::supervisor {

using lapilli::Json;

/** Thread-safety: thread-safe, except set_peers() (once, before the first resolve()). Reentrancy: the log and the fetch are called without the lock held. */
class ServiceEnv {
public:
    using Log = std::function<void(int level, const std::string& message, const Json& fields)>;
    /** fetch_peer_env (supervisor/vault_peer.hpp) over the caller's own database. */
    using PeerFetch = std::function<vault::PeerReply(secrets::MasterKeys& keys, const std::string& id, const std::string& code)>;

    ServiceEnv(const env::Reader& env, std::string root_dir, Log log);

    /** setGlobalEnv and setTopologyFromCatalog. */
    void use_catalog(const Json& catalog);
    /** How values bound at another site are asked for: `fetch` on Linux, `source` elsewhere. Without them they count as unreachable. */
    void set_peers(PeerFetch fetch, vault::VaultSource source) {
        peer_fetch_ = std::move(fetch);
        peer_source_ = std::move(source);
    }
    /** resolveInjectEnv(service), with the values that came with one request, if any. Throws when the service must not start. */
    [[nodiscard]] Json resolve(const Json& service, const Json* runtime = nullptr) const;
    /** resolveVaultEnv(service): only what the Vault gives it. Throws likewise. */
    [[nodiscard]] Json vault_values(const Json& service) const;
    /** resolveServiceInfisical: config.enc's service map entry, else the catalog's own. */
    [[nodiscard]] std::optional<Json> infisical(const Json& service) const;
    /** What every service gets from the catalog itself: the global values and the topology's. */
    [[nodiscard]] Json provided() const;

private:
    /** Asks with `keys`, which outlives it. */
    [[nodiscard]] vault::PeerSource peer_source(secrets::MasterKeys& keys) const;

    const env::Reader& env_;
    std::string root_dir_;
    Log log_;
    PeerFetch peer_fetch_;
    vault::VaultSource peer_source_;
    mutable std::mutex mutex_;
    Json global_env_ = Json::object();
    Json topology_ = Json::object();
};

} // namespace excubitor::supervisor
