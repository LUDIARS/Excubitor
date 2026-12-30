// Domain: local-control
// @spec サービスの操作の単位 / 一行の形
// The units of one service operation as they go on (spec/interface/service-control.md 「単位」): planned after the check,
// run one after another, and the rest skipped once one failed. Whoever asked follows them while they change.
#pragma once

#include <lapilli/json.hpp>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::supervisor {

using lapilli::Json;

/** Why a unit failed. `effect`: what it left behind (none, committed, partial, unknown). */
struct UnitFailure {
    std::string kind;
    bool retryable = false;
    std::string effect = "none";
};

struct ServiceUnit {
    std::string name;
    /** accepted, running, succeeded, failed or skipped. */
    std::string status = "accepted";
    std::optional<long long> started_at;
    std::optional<long long> finished_at;
    std::optional<std::string> effect;
    /** Unset: nothing to tell. */
    std::optional<Json> result;
    std::optional<UnitFailure> error;
    /** Grows with every change of the operation. */
    std::uint64_t seq = 0;

    [[nodiscard]] Json json() const;
};

/** Thread-safety: thread-safe (one operation writes, any number follow). Reentrancy: `changed` is called without the lock held and may read; `tell` likewise. */
class UnitLog {
public:
    /** `now_ms`: since the UNIX epoch. `changed`: after every change, from the operation's thread. */
    explicit UnitLog(std::function<long long()> now_ms, std::function<void()> changed = {});

    /** Adds units that wait for their turn, in this order. */
    void plan(const std::vector<std::string>& names);
    // A name that is not planned, or a unit that ended, is left as it is.
    void start(const std::string& name);
    void succeed(const std::string& name, std::optional<Json> result = std::nullopt, const std::string& effect = "none");
    /** The units after it are skipped. */
    void fail(const std::string& name, UnitFailure failure);
    /** The operation is over: follow() returns once it told the last change. */
    void end();

    [[nodiscard]] std::vector<ServiceUnit> units() const;
    /** Every unit as an array. */
    [[nodiscard]] Json json() const;
    /** Tells the units that changed since the last time, until end() or until `tell` answers false. */
    void follow(const std::function<bool(const Json& units)>& tell);

private:
    void change(const std::function<bool()>& write);
    ServiceUnit* find(const std::string& name);

    std::function<long long()> now_ms_;
    std::function<void()> changed_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::vector<ServiceUnit> units_;
    std::uint64_t seq_ = 0;
    bool ended_ = false;
};

/** The units after a restart of the supervisor: the one under way failed as `interrupted`, the rest were skipped. */
Json interrupted_units(const Json& units, long long now_ms);

} // namespace excubitor::supervisor
