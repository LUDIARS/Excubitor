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
    lapilli::Json runtime = nullptr;
};

/** How an action ended. */
struct ServiceOutcome {
    bool ok = false;
    /** Something was started or stopped. */
    bool changed = false;
    /** The error's kind; empty when ok. */
    std::string reason;
};

/** The three operations as ServiceChains has them declared. */
std::vector<portus::ChainOperation> service_operations();
/** The number of an action's operation, 0 for an unknown one. It names the saved record; no one outside sees it. */
std::uint16_t service_operation_of(const std::string& action);

/** Puts the units the supervisor tells under a unit of a chain that was started. */
class UnitMirror {
public:
    /** `unit`: the chain's root (its `call`) or one below. `detail`: false leaves the units out and keeps only how it ended. */
    UnitMirror(portus::ChainKey key, std::string unit, bool detail) : key_(std::move(key)), unit_(std::move(unit)), detail_(detail) {}
    /** The units that changed. */
    void apply(portus::ChainTree& tree, const lapilli::Json& units, std::int64_t now_ms);
    /** The supervisor's whole answer: the last units, the result, and the end of the unit. */
    void finish(portus::ChainTree& tree, const lapilli::Json& answer, std::int64_t now_ms);
    /** What finish() makes of it. */
    static ServiceOutcome outcome(const lapilli::Json& answer);

private:
    struct Unit {
        std::string name;
        std::string id;
    };
    portus::ChainKey key_;
    std::string unit_;
    bool detail_;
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
    /** The same for other work. It ends soon once stopping() is true; what it throws is logged. */
    [[nodiscard]] ServiceChains::Run run(std::function<void(const portus::ChainKey&)> work);
    /** Does one action under `unit`, which is ready to start, and ends the unit. Nullopt: stop() came first, and the unit stays open. */
    std::optional<ServiceOutcome> follow(const portus::ChainKey& key, const std::string& unit, const ServiceAction& action, bool detail = true);
    [[nodiscard]] bool stopping() const { return stopping_.load(); }
    /** Leaves the operations to the supervisor; their chains end as `interrupted` after the next start. */
    void stop();

private:
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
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
