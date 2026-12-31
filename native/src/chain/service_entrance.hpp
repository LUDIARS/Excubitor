// Domain: service-chain
// The chains of the supervised backend: the one ledger and what works for it, the entrance for other services and, where
// there are screens, theirs. The ledger and IPC stay alive until all workers finish.
#pragma once

#include "chain/http_chains.hpp"
#include "chain/service_executions.hpp"
#include "chain/service_node.hpp"

#include <lapilli/json.hpp>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::chain {

inline std::int64_t now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

struct EntranceOptions {
    /** The register of the other services; nullopt keeps their entrance shut. */
    std::optional<chain::ServiceLink> link;
    chain::ServiceNodeNames names;
    std::string lock_path;
    decltype(chain::ServiceExecutionsDeps::catalog) catalog;
    NodeChains::Log log;
    std::chrono::milliseconds lock_retry{3000};
    decltype(chain::ServiceLifecycleDeps::request) request;
    /** The chains that screens start over HTTPS; it outlives the entrance. */
    HttpChains* screens = nullptr;
    /** Operations beside service.start, service.restart and service.stop. */
    std::vector<portus::ChainOperation> more_operations;
    /** ServiceChainsDeps::goes_on: which chains the last process left are gone on with. */
    std::function<bool(const portus::ChainRecord&)> goes_on = [](const portus::ChainRecord&) { return false; };
    /** After each operation on a service. */
    std::function<void()> done = [] {};
};

/** Thread-safety: not thread-safe; what is inside runs its own threads. */
class ServiceEntrance {
public:
    ServiceEntrance(db::SharedDatabase& database, EntranceOptions options)
        : ledger_(database), store_(database), lock_(options.lock_path),
          carriage_([this](const portus::ChainKey& key, portus::ChainEnvelope& envelope, const portus::ChainUnit* root) { chain::ServiceExecutions::dress(store_, ledger_, now_ms(), key, envelope, root); },
                    options.log) {
        const auto log = options.log;
        chain::ServiceChainsDeps deps;
        deps.ledger = &ledger_;
        deps.lock = &lock_;
        deps.send = [this, screens = options.screens](const portus::ChainOutgoing& frame) {
            if (carriage_.send(frame)) return;
            if (screens == nullptr) throw std::runtime_error("an answer for a screen");
            screens->send(frame);
        };
        deps.release = [this](const portus::ChainDestination& to) { carriage_.release(to); };
        deps.goes_on = std::move(options.goes_on);
        deps.stop_units = [](const portus::ChainKey&, const std::vector<std::string>&) {};
        deps.now_ms = now_ms;
        deps.log = log;
        deps.lock_retry = options.lock_retry;
        if (options.screens != nullptr) deps.options.max_body_bytes = portus::kChainJsonMaxEnvelopeBytes;
        auto operations = chain::service_operations();
        std::ranges::move(options.more_operations, std::back_inserter(operations));
        chains_ = std::make_unique<chain::ServiceChains>(std::move(deps), std::move(operations));
        chains_->start();
        carriage_.use(*chains_);
        if (options.screens != nullptr) options.screens->use(*chains_);
        chain::ServiceLifecycleDeps work;
        work.request = std::move(options.request);
        work.done = std::move(options.done);
        work.log = log;
        lifecycle_ = std::make_unique<chain::ServiceLifecycle>(*chains_, std::move(work));
        chain::ServiceExecutionsDeps asked;
        asked.chains = chains_.get();
        asked.lifecycle = lifecycle_.get();
        asked.carriage = &carriage_;
        asked.ledger = &ledger_;
        asked.store = &store_;
        asked.catalog = std::move(options.catalog);
        asked.has_scope = [this](const std::string& service, const std::string& scope) { return node_->has_scope(service, scope); };
        asked.now_ms = now_ms;
        asked.new_id = local_control::random_uuid;
        asked.log = log;
        executions_ = std::make_unique<chain::ServiceExecutions>(std::move(asked));
        node_ = std::make_unique<chain::ServiceNode>(options.link.value_or(chain::ServiceLink{}), std::move(options.names), [log](const std::string& message) { log(30, message, lapilli::Json::object()); });
        if (!options.link) return;
        try {
            node_->open(executions_->operations());
            if (options.screens != nullptr) log(30, "service-link local IPC started", lapilli::Json::object());
        } catch (const std::exception&) {
            // The screens keep their chains without it.
            if (options.screens == nullptr) throw;
            log(50, "service-link initialization failed", lapilli::Json::object());
        }
    }
    ~ServiceEntrance() { stop(); }
    /** Ends the workers and gives the ledger back; a screen's chain is refused from then on. */
    void stop() {
        node_->stop();
        lifecycle_->stop();
        chains_->stop();
        carriage_.shut();
    }
    ServiceEntrance(const ServiceEntrance&) = delete;
    ServiceEntrance& operator=(const ServiceEntrance&) = delete;

    /** The register it goes by. */
    [[nodiscard]] std::string revision() const { return node_->revision(); }
    [[nodiscard]] ServiceChains& chains() { return *chains_; }
    [[nodiscard]] ServiceLifecycle& lifecycle() { return *lifecycle_; }
    /** The connections to other services; without a link in the options, a call on it fails. */
    [[nodiscard]] ServiceNode& node() { return *node_; }

private:
    chain::ChainLedger ledger_;
    chain::ExecutionStore store_;
    chain::LedgerLock lock_;
    chain::NodeChains carriage_;
    std::unique_ptr<chain::ServiceChains> chains_;
    std::unique_ptr<chain::ServiceLifecycle> lifecycle_;
    std::unique_ptr<chain::ServiceExecutions> executions_;
    std::unique_ptr<chain::ServiceNode> node_;
};

} // namespace excubitor::chain
