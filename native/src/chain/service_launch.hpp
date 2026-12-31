// Domain: service-chain
// @spec サービスの作業チェーン / まとめての起動と停止
// launch.start and launch.stop as chains (spec/interface/service-control.md): the tiers one after the other, the services of a
// tier side by side, each with the units of its own start or stop below it. One that fails keeps no other from its turn.
#pragma once

#include "chain/service_lifecycle.hpp"
#include "supervisor/launch.hpp"
#include "supervisor/preflight.hpp"

#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace excubitor::chain {

/** The two operations as ServiceChains has them declared. */
std::vector<portus::ChainOperation> launch_operations();
inline constexpr std::uint16_t kLaunchStart = 4;
inline constexpr std::uint16_t kLaunchStop = 5;

/** What one launch works on, read when it was asked for. */
struct LaunchPlan {
    lapilli::Json catalog;
    /** Start: with the dependencies and Corpus. In the order they were asked. */
    std::vector<std::string> codes;
    std::string actor;
    /** Start only. */
    supervisor::PreflightDeps preflight;
    /** The units the caller allows, its root included. */
    std::size_t unit_limit = 0;
};

/** Even one unit a service would not fit into `unit_limit`. */
bool too_many_services(const LaunchPlan& plan, std::uint16_t operation);

/** Thread-safety: thread-safe, except the destructor, which is the owner's. Reentrancy: none needed. */
class ServiceLaunch {
public:
    ServiceLaunch(ServiceChains& chains, ServiceLifecycle& lifecycle) : chains_(chains), lifecycle_(lifecycle) {}
    /** Its work runs in the lifecycle's threads, so they end here. */
    ~ServiceLaunch() { lifecycle_.stop(); }
    ServiceLaunch(const ServiceLaunch&) = delete;
    ServiceLaunch& operator=(const ServiceLaunch&) = delete;

    /** ServiceChains::Run for kLaunchStart or kLaunchStop. A second one at the same time fails with `launch-busy`. */
    [[nodiscard]] ServiceChains::Run run(std::uint16_t operation, LaunchPlan plan);
    /** One is under way. */
    [[nodiscard]] bool busy() const { return busy_.load(); }

private:
    struct Launch;
    void launch(Launch& launch);
    /** The codes that are not ready. False: the preflight itself failed, or stop() came. */
    bool preflight(Launch& launch);
    /** False: stop() came. */
    bool tier(Launch& launch, const supervisor::OrderedTier& tier);
    void finish(Launch& launch);

    ServiceChains& chains_;
    ServiceLifecycle& lifecycle_;
    std::atomic<bool> busy_{false};
};

} // namespace excubitor::chain
