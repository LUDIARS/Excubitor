// Domain: local-control
// What a service would be started with, worked out from the catalog, config.enc and the Vault: the
// environment (resolveInjectEnv) and the Infisical entry its required keys come from. config.enc and the
// Vault are read afresh each time. The supervisor starts services with it; the backend's preflight asks it.
#pragma once

#include "common/env.hpp"
#include "vault/vault_inject.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::supervisor {

using lapilli::Json;

/** Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: calls nothing back. */
class ServiceEnv {
public:
    using Log = std::function<void(int level, const std::string& message, const Json& fields)>;

    ServiceEnv(const env::Reader& env, std::string root_dir, Log log);

    /** setGlobalEnv and setTopologyFromCatalog. */
    void use_catalog(const Json& catalog);
    /** Before the first resolve(): how a site PC asks the head office. */
    void set_vault_source(vault::VaultSource source) { vault_source_ = std::move(source); }
    /** resolveInjectEnv(service). Throws when the service must not start. */
    [[nodiscard]] Json resolve(const Json& service) const;
    /** resolveServiceInfisical: config.enc's service map entry, else the catalog's own. */
    [[nodiscard]] std::optional<Json> infisical(const Json& service) const;

private:
    const env::Reader& env_;
    std::string root_dir_;
    Log log_;
    vault::VaultSource vault_source_;
    mutable std::mutex mutex_;
    Json global_env_ = Json::object();
    Json topology_ = Json::object();
};

} // namespace excubitor::supervisor
