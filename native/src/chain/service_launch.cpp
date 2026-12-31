// Domain: service-chain
#include "chain/service_launch.hpp"

#include "common/json_fields.hpp"
#include "process/git_head.hpp"
#include "process/listeners.hpp"
#include "process/service_version.hpp"

#include <portus/json.hpp>

#include <algorithm>
#include <mutex>
#include <optional>
#include <semaphore>
#include <set>
#include <thread>
#include <utility>

namespace excubitor::chain {
namespace {

using lapilli::Json;

/** Builds take the machine; the rest mostly waits. */
constexpr std::ptrdiff_t kBuilds = 2;
constexpr std::ptrdiff_t kAtOnce = 8;
/** `service` and what service.start and service.stop make below it. */
constexpr std::size_t kStartUnits = 7;
constexpr std::size_t kStopUnits = 3;

const char* tier_key(int tier) {
    switch (tier) {
        case 0: return "infra";
        case 1: return "cernere";
        case 2: return "corpus";
        case 3: return "uses-corpus";
        default: return "others";
    }
}

portus::Json names(const std::vector<std::string>& codes) {
    auto out = portus::Json::array();
    for (const auto& code : codes) out.push_back(code);
    return out;
}

/** Holds one place of a semaphore. */
class Place {
public:
    explicit Place(std::counting_semaphore<>* places) : places_(places) {
        if (places_ != nullptr) places_->acquire();
    }
    ~Place() {
        if (places_ != nullptr) places_->release();
    }
    Place(const Place&) = delete;
    Place& operator=(const Place&) = delete;

private:
    std::counting_semaphore<>* places_;
};

/** Services of one checkout take turns: the supervisor refuses two at once. */
std::string checkout_of(const Json& service) {
    const auto directory = process::version_directory(service);
    const auto checkout = directory ? process::locate_git_checkout(*directory) : std::nullopt;
    return checkout ? checkout->worktree_root : "service:" + fields::text_or_empty(service, "code");
}

std::size_t tiers_of(const LaunchPlan& plan, std::size_t& services) {
    const auto tiers = supervisor::order_for_start(fields::list(plan.catalog, "services"), plan.codes);
    services = 0;
    for (const auto& tier : tiers) services += tier.services.size();
    return tiers.size();
}

} // namespace

struct ServiceLaunch::Launch {
    struct Result {
        std::string code;
        ServiceOutcome outcome;
        bool skipped = false;
    };
    portus::ChainKey key;
    std::uint16_t operation = 0;
    LaunchPlan plan;
    bool detail = true;
    /** The unit of the tier before. */
    std::string before;
    std::set<std::string> not_ready;
    std::vector<Result> results;
    std::counting_semaphore<> builds{kBuilds};
    std::counting_semaphore<> places{kAtOnce};

    [[nodiscard]] bool starts() const { return operation == kLaunchStart; }
};

std::vector<portus::ChainOperation> launch_operations() {
    portus::ChainOperation start;
    start.operation = kLaunchStart;
    start.root_name = "launch-start";
    start.timeout_ms = 12'600'000;
    start.durable = true;
    start.required_units = 2;
    start.required_depth = 4;
    portus::ChainOperation stop = start;
    stop.operation = kLaunchStop;
    stop.root_name = "launch-stop";
    stop.timeout_ms = 480'000;
    stop.required_units = 1;
    return {start, stop};
}

bool too_many_services(const LaunchPlan& plan, std::uint16_t operation) {
    std::size_t services = 0;
    const std::size_t tiers = tiers_of(plan, services);
    return (operation == kLaunchStart ? 2 : 1) + tiers + services > plan.unit_limit;
}

ServiceChains::Run ServiceLaunch::run(std::uint16_t operation, LaunchPlan plan) {
    return lifecycle_.run([this, operation, plan = std::move(plan)](const portus::ChainKey& key) {
        if (busy_.exchange(true)) {
            (void)chains_.change(key, [&](portus::ChainTree& tree, std::int64_t now_ms) { (void)tree.fail(key.call, {"launch-busy", true, std::nullopt}, portus::UnitEffect::none, now_ms); });
            return;
        }
        struct Free {
            std::atomic<bool>& busy;
            ~Free() { busy = false; }
        } free{busy_};
        Launch one;
        one.key = key;
        one.operation = operation;
        one.plan = plan;
        launch(one);
    });
}

void ServiceLaunch::launch(Launch& launch) {
    std::size_t services = 0;
    const std::size_t count = tiers_of(launch.plan, services);
    launch.detail = 2 + count + services * (launch.starts() ? kStartUnits : kStopUnits) <= launch.plan.unit_limit;
    (void)chains_.change(launch.key, [&](portus::ChainTree& tree, std::int64_t now_ms) { (void)tree.start(launch.key.call, now_ms); });
    if (launch.starts() && !preflight(launch)) return;
    auto tiers = supervisor::order_for_start(fields::list(launch.plan.catalog, "services"), launch.plan.codes);
    if (!launch.starts()) std::ranges::reverse(tiers);
    for (const auto& each : tiers) {
        if (!tier(launch, each)) return;
    }
    finish(launch);
}

bool ServiceLaunch::preflight(Launch& launch) {
    std::string unit;
    (void)chains_.change(launch.key, [&](portus::ChainTree& tree, std::int64_t now_ms) {
        portus::UnitSpec spec;
        spec.name = "preflight";
        spec.start = true;
        unit = tree.add(launch.key.call, spec, now_ms).unit;
    });
    std::vector<std::string> ready;
    std::vector<std::string> not_ready;
    try {
        for (const auto& service : supervisor::run_preflight(fields::list(launch.plan.catalog, "services"), launch.plan.codes, launch.plan.preflight, process::list_listeners())) {
            (service.ready ? ready : not_ready).push_back(service.code);
        }
    } catch (const std::exception&) {
        (void)chains_.change(launch.key, [&](portus::ChainTree& tree, std::int64_t now_ms) {
            (void)tree.fail(unit, {"preflight-failed", true, std::nullopt}, portus::UnitEffect::none, now_ms);
            (void)tree.set_data(portus::Json::object({{"results", portus::Json::array()}}), now_ms);
            (void)tree.finish(launch.key.call, now_ms, portus::UnitEffect::none);
        });
        return false;
    }
    launch.not_ready.insert(not_ready.begin(), not_ready.end());
    (void)chains_.change(launch.key, [&](portus::ChainTree& tree, std::int64_t now_ms) {
        (void)tree.set_result(unit, portus::Json::object({{"ready", names(ready)}, {"notReady", names(not_ready)}}));
        (void)tree.finish(unit, now_ms, portus::UnitEffect::none);
    });
    launch.before = unit;
    return !lifecycle_.stopping();
}

bool ServiceLaunch::tier(Launch& launch, const supervisor::OrderedTier& tier) {
    struct Work {
        ServiceAction action;
        std::string unit;
        bool builds = false;
        std::optional<ServiceOutcome> outcome;
    };
    // By checkout, each in the order of the tier.
    std::map<std::string, std::vector<Work>> turns;
    std::vector<std::string> order;
    std::map<std::string, Launch::Result> results;
    /** Told in the order of the tier. */
    const auto tell = [&] {
        for (const Json& service : tier.services) launch.results.push_back(std::move(results.at(fields::text_or_empty(service, "code"))));
    };
    for (const Json& service : tier.services) {
        const std::string code = fields::text_or_empty(service, "code");
        const char* reason = nullptr;
        if (code == "excubitor" || code == "excubitor-viewer-dmz") reason = "excubitor-itself";
        else if (launch.starts() && fields::is_true(service, "disabled")) reason = "disabled";
        else if (launch.not_ready.contains(code)) reason = "not-ready";
        if (reason != nullptr) {
            results[code] = {code, {false, false, reason}, true};
            continue;
        }
        Work work;
        work.action = {code, launch.starts() ? "start" : "stop", false, launch.plan.actor};
        work.builds = launch.starts() && !fields::text_or_empty(service, "build_command").empty();
        const std::string checkout = checkout_of(service);
        if (!turns.contains(checkout)) order.push_back(checkout);
        turns[checkout].push_back(std::move(work));
    }
    if (turns.empty()) {
        tell();
        return !lifecycle_.stopping();
    }

    std::string unit;
    (void)chains_.change(launch.key, [&](portus::ChainTree& tree, std::int64_t now_ms) {
        portus::UnitSpec spec;
        spec.name = "tier";
        spec.key = tier_key(tier.tier);
        spec.after = launch.before;
        spec.required = false;
        spec.start = true;
        unit = tree.add(launch.key.call, spec, now_ms).unit;
        for (const auto& checkout : order) {
            std::string previous;
            for (Work& work : turns[checkout]) {
                portus::UnitSpec service;
                service.name = "service";
                service.key = work.action.code;
                service.after = previous;
                service.required = false;
                previous = work.unit = tree.add(unit, service, now_ms).unit;
            }
        }
    });
    // The chain has ended (its deadline): what is not started yet is left alone.
    if (unit.empty()) return false;

    std::vector<std::thread> threads;
    threads.reserve(order.size());
    for (const auto& checkout : order) {
        threads.emplace_back([this, &launch, &works = turns[checkout]] {
            for (Work& work : works) {
                Place build(work.builds ? &launch.builds : nullptr);
                Place place(&launch.places);
                if (lifecycle_.stopping()) return;
                work.outcome = lifecycle_.follow(launch.key, work.unit, work.action, launch.detail);
            }
        });
    }
    for (auto& thread : threads) thread.join();
    if (lifecycle_.stopping()) return false;

    std::int64_t done = 0;
    std::int64_t failed = 0;
    bool changed = false;
    for (const auto& checkout : order) {
        for (const Work& work : turns[checkout]) {
            const ServiceOutcome outcome = work.outcome.value_or(ServiceOutcome{});
            ++(outcome.ok ? done : failed);
            changed = changed || outcome.changed;
            results[work.action.code] = {work.action.code, outcome, false};
        }
    }
    tell();
    (void)chains_.change(launch.key, [&](portus::ChainTree& tree, std::int64_t now_ms) {
        (void)tree.set_result(unit, portus::Json::object({{launch.starts() ? "started" : "stopped", done}, {"failed", failed}}));
        if (failed == 0) (void)tree.finish(unit, now_ms, changed ? portus::UnitEffect::committed : portus::UnitEffect::none);
        else (void)tree.fail(unit, {"child-failed", false, std::nullopt}, changed ? portus::UnitEffect::partial : portus::UnitEffect::none, now_ms);
    });
    launch.before = unit;
    return true;
}

void ServiceLaunch::finish(Launch& launch) {
    auto results = portus::Json::array();
    for (const auto& result : launch.results) {
        results.push_back(portus::Json::object({{"code", result.code}, {"ok", result.outcome.ok}, {"skipped", result.skipped},
                                                {"reason", result.outcome.reason.empty() ? portus::Json(nullptr) : portus::Json(result.outcome.reason)}}));
    }
    const bool all = std::ranges::all_of(launch.results, [](const Launch::Result& result) { return result.outcome.ok; });
    const bool changed = std::ranges::any_of(launch.results, [](const Launch::Result& result) { return result.outcome.changed; });
    (void)chains_.change(launch.key, [&](portus::ChainTree& tree, std::int64_t now_ms) {
        (void)tree.set_data(portus::Json::object({{"results", results}}), now_ms);
        if (all) (void)tree.finish(launch.key.call, now_ms, changed ? portus::UnitEffect::committed : portus::UnitEffect::none);
        else (void)tree.fail(launch.key.call, {launch.starts() ? "some-not-started" : "some-not-stopped", false, std::nullopt}, changed ? portus::UnitEffect::partial : portus::UnitEffect::none, now_ms);
    });
}

} // namespace excubitor::chain
