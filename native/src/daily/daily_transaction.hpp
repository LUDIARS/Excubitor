// Domain: update
// DailyRepositoryTransaction (src/update/daily/transaction.ts): one repository's update, with a
// checkpoint saved at every side-effect boundary so a crash at any point can be rolled back.
//   update:   prepare (unchanged -> "unchanged") -> record which services run -> checkpoint
//             -> stop them -> HEAD still `before` -> merge --ff-only -> submodules -> the catalog
//             again (a service that moved or vanished fails the update) -> build -> HEAD is
//             `after` -> start them and wait until healthy -> "updated". Any failure records
//             "update-failed" and rolls back.
//   rollback: stop -> HEAD is before or after -> reset --keep before -> submodules -> the catalog
//             -> build -> start (stopping them again if that fails) -> "rolled-back".
#pragma once
#include "daily/daily_command.hpp"
#include "daily/daily_repositories.hpp"
#include <lapilli/json.hpp>
#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace excubitor::daily {

using lapilli::Json;

/** createDailyRuntime's operations (the supervisor's service control). Each may throw. */
struct DailyRuntime {
    /** The catalog, refreshed (global env and registry reloaded). */
    std::function<Json()> catalog;
    std::function<bool(const Json& service)> running;
    std::function<void(const Json& service)> stop;
    std::function<void(const Json& service)> start;
    std::function<bool(const Json& service)> healthy;
};

/** waitDailyHealthy: three healthy rounds in a row, 2 s apart, within `timeout` (120 s). */
struct WaitHealthyOptions {
    std::chrono::milliseconds timeout{120000};
    std::chrono::milliseconds interval{2000};
    std::function<void(std::chrono::milliseconds)> sleep;
    std::function<std::chrono::steady_clock::time_point()> now;
};
void wait_daily_healthy(const std::vector<Json>& services, const DailyRuntime& runtime, const WaitHealthyOptions& options = {});

struct DailyTransactionDeps {
    DailyRuntime runtime;
    DailyCommand command = daily_command;
    std::function<void(const std::string& path, const Json& services)> build;
    std::function<PreparedRepository(const std::string& path)> prepare;
    std::function<void(const std::string& path, const std::string& branch, const std::vector<std::string>& hashes)> assert_expected;
    /** saveDailyRun. */
    std::function<void(const Json& run)> save;
    std::function<void(const std::vector<Json>& services)> wait_healthy;
};

class DailyTransaction {
public:
    explicit DailyTransaction(DailyTransactionDeps deps);

    /** Throws only what the rollback after a failed update threw (the run then keeps its checkpoint). */
    void update(const DailyRepository& repository, Json& run);
    /** Rolls back run.checkpoint (nothing when there is none). Throws when it cannot. */
    void rollback(Json& run);

private:
    void phase(Json& run, const std::string& phase);
    void submodules(const std::string& path);
    void stop(const std::vector<Json>& services);
    void start(const std::vector<Json>& services);

    DailyTransactionDeps deps_;
};

} // namespace excubitor::daily
