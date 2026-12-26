// Domain: test-environment
// The entrance for other services as the backend puts it together, with keys, a credential and a supervisor of the test's.
#pragma once

#include "chain/service_executions.hpp"
#include "chain/service_node.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::test {

/** The `serviceAuth` every caller of a test sends; the form of a real one is not settled. */
inline constexpr const char* kSecret = "test-credential";

inline std::int64_t now_ms() { return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count(); }

struct EntranceOptions {
    celeritas::Identity identity;
    /** The SHA-256 of a key, and whose it is. */
    std::map<std::string, std::string> callers;
    std::string lock_path;
    std::string local_name;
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
        asked.now_ms = now_ms;
        asked.new_id = local_control::random_uuid;
        asked.log = log;
        executions_ = std::make_unique<chain::ServiceExecutions>(std::move(asked));
        chain::ServiceNodeOptions node;
        node.identity = std::move(options.identity);
        node.callers = std::move(options.callers);
        node.verify = [](const celeritas::Credentials& credentials) -> std::optional<celeritas::Caller> {
            if (credentials.service_auth != kSecret) return std::nullopt;
            return celeritas::Caller{.service = credentials.connected_service, .subject = {}};
        };
        node.operations = executions_->operations();
        node.local_name = std::move(options.local_name);
        auto opened = chain::open_service_node(std::move(node));
        if (!opened.node) throw std::runtime_error(opened.reason);
        node_ = std::move(opened.node);
    }
    ~ServiceEntrance() {
        node_->stop();
        lifecycle_->stop();
        chains_->stop();
        carriage_.shut();
    }
    ServiceEntrance(const ServiceEntrance&) = delete;
    ServiceEntrance& operator=(const ServiceEntrance&) = delete;

private:
    chain::ChainLedger ledger_;
    chain::ExecutionStore store_;
    chain::LedgerLock lock_;
    chain::NodeChains carriage_;
    std::unique_ptr<chain::ServiceChains> chains_;
    std::unique_ptr<chain::ServiceLifecycle> lifecycle_;
    std::unique_ptr<chain::ServiceExecutions> executions_;
    std::unique_ptr<celeritas::Node> node_;
};

} // namespace excubitor::test
