// Domain: service-chain
// @spec サービスの作業チェーン / Concordia からの実行
// What Concordia asks this service for (spec/interface/service-execute.md): Describe, Execute, GetStatus, GetResult and Cancel,
// and the two operations on a chain. An Execute is a chain of ServiceChains whose `data` is the contract's snapshot and result.
#pragma once

#include "chain/execution_store.hpp"
#include "chain/node_chains.hpp"
#include "chain/service_lifecycle.hpp"

#include <celeritas/operation.hpp>
#include <lapilli/json.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::chain {

struct ServiceExecutionsDeps {
    ServiceChains* chains = nullptr;
    ServiceLifecycle* lifecycle = nullptr;
    NodeChains* carriage = nullptr;
    ChainLedger* ledger = nullptr;
    ExecutionStore* store = nullptr;
    /** The catalog that holds now. */
    std::function<std::shared_ptr<const lapilli::Json>()> catalog;
    /** The service has the scope at Cernere (ServiceNode::has_scope). */
    std::function<bool(const std::string& service, const std::string& scope)> has_scope;
    /** Milliseconds since the UNIX epoch. */
    std::function<std::int64_t()> now_ms;
    std::function<std::string()> new_id;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

/** Thread-safety: thread-safe. Reentrancy: none needed. */
class ServiceExecutions {
public:
    explicit ServiceExecutions(ServiceExecutionsDeps deps) : deps_(std::move(deps)) {}
    ServiceExecutions(const ServiceExecutions&) = delete;
    ServiceExecutions& operator=(const ServiceExecutions&) = delete;

    /** For celeritas::NodeOptions. They use this object until the node stopped. */
    [[nodiscard]] std::vector<celeritas::Operation> operations();

    /** NodeChains::Dress: `data` with the snapshot and, once the chain ended, the result. */
    static void dress(ExecutionStore& store, ChainLedger& ledger, std::int64_t now_ms, const portus::ChainKey& key, portus::ChainEnvelope& envelope, const portus::ChainUnit* root);

private:
    void describe(const celeritas::Request& request, const celeritas::Reply& reply) const;
    void execute(const celeritas::Request& request, const celeritas::Reply& reply);
    /** GetStatus, GetResult and Cancel. */
    void look_up(const celeritas::Request& request, const celeritas::Reply& reply) const;
    void read_chain(const celeritas::Request& request, const celeritas::Reply& reply) const;
    void cancel_chain(const celeritas::Request& request, const celeritas::Reply& reply) const;
    /** Why this Execute cannot begin; nullopt when it can. */
    [[nodiscard]] std::optional<ServiceError> refusal(const ExecuteRequest& request, bool conflicts) const;
    [[nodiscard]] ServiceChains::Run run(const Execution& execution, const portus::Json& args, const portus::Json* runtime) const;

    ServiceExecutionsDeps deps_;
    /** One Execute at a time: the look at what is there and the new row belong together. */
    std::mutex executing_;
};

} // namespace excubitor::chain
