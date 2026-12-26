// Domain: service-chain
// @spec サービスの作業チェーン / 受け付けてから答えるまで
// The units of a chain whose work one thread does: added, begun and ended by hand, and each change told at once. What the tree
// does not take any more (the chain's time is over, it was cancelled) changes nothing.
#pragma once

#include "chain/service_chains.hpp"

#include <atomic>
#include <chrono>
#include <optional>
#include <string>

namespace excubitor::chain {

/** A unit's own word for a refusal somewhere else: "colab_site_busy" without its prefix is "site-busy". `otherwise`: for what cannot be one. */
std::string kind_of(const std::string& code, const std::string& prefix, const char* otherwise);

/** nlohmann's value as Portus has it. */
portus::Json chain_value(const lapilli::Json& value);

/** False: the work is to stop. */
bool wait_for(const std::atomic<bool>& stopping, std::chrono::milliseconds time);

/** Where a unit goes in the tree. */
struct UnitPlace {
    /** Empty: the root. */
    std::string under = {};
    std::string after = {};
    /** False: it only waits, until start(). */
    bool start = true;
};

/** Thread-safety: not thread-safe. Reentrancy: calls ServiceChains::change. */
class StepUnits {
public:
    /** Begins the root. */
    StepUnits(ServiceChains& chains, portus::ChainKey key);

    std::string add(const char* name, const UnitPlace& place = {});
    void start(const std::string& unit);
    /** `result`: null gives none. */
    void done(const std::string& unit, portus::UnitEffect effect, const portus::Json& result = {});
    void failed(const std::string& unit, const portus::ChainProblem& problem, portus::UnitEffect effect);
    void cancelled(const std::string& unit, portus::UnitEffect effect);

    /** The root's own part is over; what it is worth is in its units. */
    void end(portus::UnitEffect effect, const std::optional<portus::Json>& data = std::nullopt);
    /** The units went well, and yet there is nothing to give. */
    void end_failed(const char* kind);
    /** After a cancel: everything has stopped. */
    void end_cancelled(portus::UnitEffect effect, const std::optional<portus::Json>& data = std::nullopt);

private:
    ServiceChains& chains_;
    const portus::ChainKey key_;
};

} // namespace excubitor::chain
