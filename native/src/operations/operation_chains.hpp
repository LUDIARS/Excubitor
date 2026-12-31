// Domain: service-chain
// @spec サービスの作業チェーン / 更新と配備
// operation.request and service.update as chains (spec/interface/operations.md): the queue does the work as before, and each
// unit it is at becomes a unit of the chain, with the supervisor's own below a start or a restart.
#pragma once

#include "chain/service_chains.hpp"
#include "chain/service_lifecycle.hpp"
#include "operations/accept.hpp"
#include "operations/runner.hpp"
#include "update/apply.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::operations {

/** The operations as ServiceChains has them declared. */
std::vector<portus::ChainOperation> operation_chain_declarations();
/** The number of an action's operation, 0 for one that is no chain. It names the saved record; no one outside sees it. */
std::uint16_t chain_operation_of(const std::string& action);

/** How long such a chain may take. */
std::int64_t chain_timeout_ms_of(const std::string& action);

/** service.update of a service of the catalog. */
Prepared prepare_service_update(const std::string& code, const std::string& actor, const update::ApplyOptions& options, const AcceptDeps& deps);

struct OperationChainsDeps {
    chain::ServiceChains* chains = nullptr;
    chain::ServiceLifecycle* lifecycle = nullptr;
    AcceptDeps accept;
    update::WorkSlots* slots = nullptr;
    std::function<update::Occupancy(const Record&)> occupies;
    std::function<void(int level, const std::string& message, const Json& fields)> log;
};

/** Thread-safety: thread-safe. Reentrancy: none needed. */
class OperationChains {
public:
    explicit OperationChains(OperationChainsDeps deps) : deps_(std::move(deps)) {}
    OperationChains(const OperationChains&) = delete;
    OperationChains& operator=(const OperationChains&) = delete;

    /** The refusal of a request that would have to wait: another runs in its way, or the daily update does. */
    [[nodiscard]] std::optional<Rejection> busy(const Prepared& prepared) const;
    /** ServiceChains::Run for a request that was checked. */
    [[nodiscard]] chain::ServiceChains::Run run(Prepared prepared, Requester requester = {});
    /** ServiceChainsDeps::goes_on: a restart of Excubitor itself that was asked for as a chain, and whose end this process will see. */
    [[nodiscard]] static bool goes_on(const portus::ChainRecord& chain, OperationStore& store);
    /** RunnerDeps::resumed: writes on in the chain the request was asked with; null when it has none, or none that goes on. */
    [[nodiscard]] std::shared_ptr<Follower> resumed(const Record& operation, const std::atomic<bool>& stopping) const;
    /** RunnerDeps::follower */
    [[nodiscard]] std::shared_ptr<Follower> follower(const std::string& id);

private:
    const OperationChainsDeps deps_;
    std::mutex mutex_;
    /** Of the requests that wait in the queue. */
    std::map<std::string, std::shared_ptr<Follower>> followers_;
};

} // namespace excubitor::operations
