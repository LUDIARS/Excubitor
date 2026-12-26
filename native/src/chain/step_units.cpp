// Domain: service-chain
#include "chain/step_units.hpp"

#include <algorithm>
#include <thread>
#include <utility>

namespace excubitor::chain {

using portus::ChainTree;

std::string kind_of(const std::string& code, const std::string& prefix, const char* otherwise) {
    std::string out = code.starts_with(prefix) ? code.substr(prefix.size()) : code;
    std::ranges::replace(out, '_', '-');
    return portus::chain_name_valid(out) ? out : otherwise;
}

portus::Json chain_value(const lapilli::Json& value) { return portus::Json::parse(lapilli::json::stringify(value)); }

bool wait_for(const std::atomic<bool>& stopping, std::chrono::milliseconds time) {
    constexpr std::chrono::milliseconds kLook{50};
    for (auto left = time; left.count() > 0 && !stopping; left -= kLook) std::this_thread::sleep_for((std::min)(left, kLook));
    return !stopping;
}

StepUnits::StepUnits(ServiceChains& chains, portus::ChainKey key) : chains_(chains), key_(std::move(key)) { start(key_.call); }

std::string StepUnits::add(const char* name, const UnitPlace& place) {
    std::string unit;
    chains_.change(key_, [&](ChainTree& tree, std::int64_t now_ms) {
        portus::UnitSpec spec;
        spec.name = name;
        spec.after = place.after;
        spec.start = place.start;
        unit = tree.add(place.under.empty() ? key_.call : place.under, spec, now_ms).unit;
    });
    return unit;
}

void StepUnits::start(const std::string& unit) {
    chains_.change(key_, [&](ChainTree& tree, std::int64_t now_ms) { (void)tree.start(unit, now_ms); });
}

void StepUnits::done(const std::string& unit, portus::UnitEffect effect, const portus::Json& result) {
    chains_.change(key_, [&](ChainTree& tree, std::int64_t now_ms) {
        if (!result.is_null()) (void)tree.set_result(unit, result);
        (void)tree.finish(unit, now_ms, effect);
    });
}

void StepUnits::failed(const std::string& unit, const portus::ChainProblem& problem, portus::UnitEffect effect) {
    chains_.change(key_, [&](ChainTree& tree, std::int64_t now_ms) { (void)tree.fail(unit, problem, effect, now_ms); });
}

void StepUnits::cancelled(const std::string& unit, portus::UnitEffect effect) {
    chains_.change(key_, [&](ChainTree& tree, std::int64_t now_ms) { (void)tree.confirm_cancelled(unit, effect, now_ms); });
}

void StepUnits::end(portus::UnitEffect effect, const std::optional<portus::Json>& data) {
    chains_.change(key_, [&](ChainTree& tree, std::int64_t now_ms) {
        if (data && tree.set_data(*data, now_ms) == portus::ChainChange::too_large) (void)tree.fail(key_.call, {"values-too-large", false, {}}, effect, now_ms);
        else (void)tree.finish(key_.call, now_ms, effect);
    });
}

void StepUnits::end_failed(const char* kind) { failed(key_.call, {kind, false, {}}, portus::UnitEffect::none); }

void StepUnits::end_cancelled(portus::UnitEffect effect, const std::optional<portus::Json>& data) {
    chains_.change(key_, [&](ChainTree& tree, std::int64_t now_ms) {
        if (data) (void)tree.set_data(*data, now_ms);
        (void)tree.confirm_cancelled(key_.call, effect, now_ms);
    });
}

} // namespace excubitor::chain
