// Domain: service-startup
// killService (manager.ts) for the services the registry holds. An adopted process is stopped
// only after its identity is verified again: a recycled pid is never killed. Spawned children
// (3c-2) join the same entry point.
#pragma once

#include "db/sqlite.hpp"
#include "process/identity.hpp"
#include "process/registry.hpp"

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>

namespace excubitor::process {

class StopError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct StopDeps {
    /** verifyProcessIdentity: the identity when the pid still has the recorded start time. */
    std::function<std::optional<Identity>(long long pid, EpochMs started_at)> verify;
    std::function<bool(long long)> is_alive;
    /** treeKill; throws when the tree survives. */
    std::function<void(long long)> tree_kill;
    /** updateInstanceStatus(code, state, null, exit_code). */
    std::function<void(const std::string& code, const std::string& state, std::optional<long long> exit_code)> record;
};

/** The OS and the DB. */
StopDeps default_stop_deps(db::Database& database);

/**
 * killService: true when the service was stopped (or had already exited, or pending work was
 * cancelled); false when nothing was managed. Throws StopError when a live process cannot be
 * verified as ours (it is not killed) or survives the kill.
 */
bool kill_service(ProcessRegistry& registry, const std::string& code, const StopDeps& deps);

} // namespace excubitor::process
