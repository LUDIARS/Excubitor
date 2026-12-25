// Domain: service-chain
// @spec サービスの作業チェーン / サービスの操作
// service.start, service.restart and service.stop as chains (spec/interface/service-control.md): the supervisor does the work
// and tells its units over IPC version 2; here they become the units of the chain. The supervisor goes on when this process
// restarts, so an operation there has a name that comes from the chain's.
#pragma once

#include "chain/service_chains.hpp"
#include "local_control/client.hpp"

#include <lapilli/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace excubitor::chain {

/** One start, restart or stop. */
struct ServiceAction {
    std::string code;
    /** start, restart or stop */
    std::string action;
    /** The caller has just built the checkout. */
    bool built = false;
    std::string actor;
};

/** The three operations as ServiceChains has them declared. */
std::vector<portus::ChainOperation> service_operations();
/** The number of an action's operation, 0 for an unknown one. It names the saved record; no one outside sees it. */
std::uint16_t service_operation_of(const std::string& action);

/** Puts the units the supervisor tells into a chain, whose root is started here. */
class UnitMirror {
public:
    explicit UnitMirror(portus::ChainKey key) : key_(std::move(key)) {}
    /** The units that changed. */
    void apply(portus::ChainTree& tree, const lapilli::Json& units, std::int64_t now_ms);
    /** The supervisor's whole answer: the last units, the result, and the end of the root. */
    void finish(portus::ChainTree& tree, const lapilli::Json& answer, std::int64_t now_ms);

private:
    struct Unit {
        std::string name;
        std::string id;
    };
    portus::ChainKey key_;
    std::vector<Unit> units_;
};

struct ServiceLifecycleDeps {
    /** local_control::request_service_units. */
    std::function<lapilli::Json(const local_control::UnitRequest&, const std::function<void(const lapilli::Json&)>& units, const local_control::ClientOptions&)> request;
    /** After an operation: the containers may have changed. */
    std::function<void()> done = [] {};
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
    /** While the supervisor is away: the pause before it is asked again, and how often. */
    std::chrono::milliseconds retry_delay{2'000};
    int retries = 30;
};

/** Thread-safety: thread-safe, except stop() and the destructor, which are the owner's. Reentrancy: `request` and `done` are called without the lock held. */
class ServiceLifecycle {
public:
    ServiceLifecycle(ServiceChains& chains, ServiceLifecycleDeps deps) : chains_(chains), deps_(std::move(deps)) {}
    ~ServiceLifecycle() { stop(); }
    ServiceLifecycle(const ServiceLifecycle&) = delete;
    ServiceLifecycle& operator=(const ServiceLifecycle&) = delete;

    /** ServiceChains::Run for one action: the work goes on in a thread of its own. */
    [[nodiscard]] ServiceChains::Run run(ServiceAction action);
    /** Leaves the operations to the supervisor; their chains end as `interrupted` after the next start. */
    void stop();

private:
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    void follow(const portus::ChainKey& key, const ServiceAction& action);
    /** False when stop() came first. */
    bool pause(std::chrono::milliseconds time);

    ServiceChains& chains_;
    ServiceLifecycleDeps deps_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::atomic<bool> stopping_{false};
    std::list<Worker> workers_;
};

} // namespace excubitor::chain
