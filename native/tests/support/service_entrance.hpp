// Domain: test-environment
// The entrance for other services as the backend puts it together, with a key, an authority and a supervisor of the test's.
#pragma once

#include "chain/service_executions.hpp"
#include "chain/service_node.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::test {

inline std::int64_t now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

struct EntranceOptions {
    chain::ServiceLink link;
    chain::ServiceNodeNames names;
    std::string lock_path;
    /** The catalog, as JSON. */
    std::string services;
    decltype(chain::ServiceLifecycleDeps::request) request;
};

/** Thread-safety: not thread-safe; what is inside runs its own threads. */
class ServiceEntrance {
public:
    ServiceEntrance(db::SharedDatabase& database, EntranceOptions options)
        : ledger_(database), store_(database), lock_(options.lock_path),
          carriage_([this](const portus::ChainKey& key, portus::ChainEnvelope& envelope, const portus::ChainUnit* root) { chain::ServiceExecutions::dress(store_, ledger_, now_ms(), key, envelope, root); },
                    [](int, const std::string& message, const lapilli::Json&) { throw std::runtime_error(message); }) {
        const auto log = [](int, const std::string&, const lapilli::Json&) {};
        chain::ServiceChainsDeps deps;
        deps.ledger = &ledger_;
        deps.lock = &lock_;
        deps.send = [this](const portus::ChainOutgoing& frame) {
            if (!carriage_.send(frame)) throw std::runtime_error("an answer for a screen");
        };
        deps.release = [this](const portus::ChainDestination& to) { carriage_.release(to); };
        deps.stop_units = [](const portus::ChainKey&, const std::vector<std::string>&) {};
        deps.now_ms = now_ms;
        deps.log = log;
        deps.lock_retry = std::chrono::milliseconds(10);
        chains_ = std::make_unique<chain::ServiceChains>(std::move(deps), chain::service_operations());
        chains_->start();
        carriage_.use(*chains_);
        chain::ServiceLifecycleDeps work;
        work.request = std::move(options.request);
        work.log = log;
        lifecycle_ = std::make_unique<chain::ServiceLifecycle>(*chains_, std::move(work));
        chain::ServiceExecutionsDeps asked;
        asked.chains = chains_.get();
        asked.lifecycle = lifecycle_.get();
        asked.carriage = &carriage_;
        asked.ledger = &ledger_;
        asked.store = &store_;
        asked.catalog = [catalog = std::make_shared<const lapilli::Json>(lapilli::json::parse(options.services))] { return catalog; };
        asked.has_scope = [this](const std::string& service, const std::string& scope) { return node_->has_scope(service, scope); };
        asked.now_ms = now_ms;
        asked.new_id = local_control::random_uuid;
        asked.log = log;
        executions_ = std::make_unique<chain::ServiceExecutions>(std::move(asked));
        node_ = std::make_unique<chain::ServiceNode>(std::move(options.link), std::move(options.names), [](const std::string&) {});
        node_->open(executions_->operations());
    }
    ~ServiceEntrance() {
        node_->stop();
        lifecycle_->stop();
        chains_->stop();
        carriage_.shut();
    }
    ServiceEntrance(const ServiceEntrance&) = delete;
    ServiceEntrance& operator=(const ServiceEntrance&) = delete;

    /** The register it goes by. */
    [[nodiscard]] std::string revision() const { return node_->revision(); }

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

} // namespace excubitor::test
