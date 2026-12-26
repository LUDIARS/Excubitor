// Domain: federation
// The rest of an update of Excubitor itself, after its backend came back (src/federation/operations/self-recovery.ts,
// self-viewer.ts): the supervisor is restarted too, then the viewer when it was running. Each step is written down
// before it is taken, so that a step whose end nobody saw is never taken twice.
#pragma once

#include "local_control/service_adapter.hpp"
#include "operations/store.hpp"
#include "operations/supervisor_restart.hpp"
#include "update/progress.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <string>

namespace excubitor::operations {

struct RecoveryDeps {
    std::function<std::shared_ptr<const Json>()> catalog;
    OperationStore* store = nullptr;
    const local_control::ServiceAdapter* control = nullptr;
    std::string root;
    /** What the supervisor must call the running backend. */
    long long own_pid = 0;
    std::function<supervisor::SupervisorGeneration(const std::string& root)> generation = supervisor::read_supervisor_generation;
    std::function<std::optional<supervisor::SupervisorVersion>(const std::string& root)> version = supervisor::read_supervisor_version;
    std::function<RestartCommand(const supervisor::SupervisorGeneration&)> plan;
    std::function<void(const RestartCommand&)> restart;
    std::chrono::milliseconds timeout{120'000};
    std::chrono::milliseconds poll{500};
};

/** recoverSelfService. Throws std::runtime_error with the reason it could not be finished. */
void recover_self(Record& operation, const std::string& expected_hash, const std::atomic<bool>& stopping, const RecoveryDeps& deps,
                  update::Progress& progress = update::Progress::none());

} // namespace excubitor::operations
