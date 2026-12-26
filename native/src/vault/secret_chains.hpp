// Domain: secrets
// @spec サービスの作業チェーン / 秘密の値
// secrets.resolve as a chain (spec/interface/secrets.md): the values bound to one service, from this site's Vault or from the
// head office. The operation is `status-only`: the ledger keeps which units there were and how they ended, never a value.
#pragma once

#include "chain/chain_work.hpp"
#include "chain/own_contract.hpp"
#include "chain/service_chains.hpp"
#include "vault/vault_inject.hpp"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::vault {

struct SecretChainsDeps {
    chain::ServiceChains* chains = nullptr;
    SharedVault* vault = nullptr;
    /** On a site PC: the head office's values, and whether the catalog lets a service use those it gave last. */
    VaultSource source;
    std::function<bool(const std::string& service)> cache_allowed;
    /** excubitor.secrets.agent; never a value or a name of one. */
    std::function<void(int level, const std::string& message, const Json& fields)> log;
};

struct SecretRequest {
    std::string service;
    /** Empty: all. */
    std::vector<std::string> keys;
};

/** For ServiceChains. */
portus::ChainOperation secret_chain_declaration();

/** Thread-safety: thread-safe, except stop() and the destructor, which are the owner's. Reentrancy: SecretChainsDeps is called without the lock held. */
class SecretChains {
public:
    explicit SecretChains(SecretChainsDeps deps) : deps_(std::move(deps)) {}

    /** What does it; nullopt when two of this service's are under way. The place is given back when the work ended or the Run was dropped. */
    std::optional<chain::ServiceChains::Run> run(SecretRequest request);
    void stop() { work_.stop(); }

    /**
     * secrets.resolve for a connected service (chain::kSecretsResolve): its own values, under the name Cernere registered it with.
     * `has_scope`: ServiceNode::has_scope.
     */
    celeritas::Operation operation(chain::NodeChains& carriage, std::function<bool(const std::string& service, const std::string& scope)> has_scope);

private:
    /** How many are under way for each service. Shared with the leases, which may outlive this object. */
    struct Places {
        std::mutex mutex;
        std::map<std::string, int> active;
    };
    using Lease = std::shared_ptr<void>;
    [[nodiscard]] Lease take(const std::string& service) const;
    void resolve(const portus::ChainKey& key, const SecretRequest& request) const;

    const SecretChainsDeps deps_;
    const std::shared_ptr<Places> places_ = std::make_shared<Places>();
    chain::ChainWork work_;
};

} // namespace excubitor::vault
