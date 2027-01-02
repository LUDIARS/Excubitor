// Domain: service-startup
// reconcile.ts: rebuild ownership at boot. Rows the DB still calls running / pending (or crashed
// with a pid) are checked against the live process (same creation time = ours, re-adopted;
// otherwise crashed), then services with no usable record are picked up by the live process
// that alone holds their declared port. Container port forwarders and tailscaled's serve
// listeners are never adopted. The steps and their order match Node so that the same
// sequence of checks is made (adoptDeclaredPortOwners's tests are transcribed in C++).
#pragma once

#include "db/sqlite.hpp"
#include "process/describe.hpp"
#include "process/identity.hpp"
#include "process/listeners.hpp"
#include "process/registry.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::process {

struct ReconcileResult {
    std::vector<std::string> adopted;
    std::vector<std::string> crashed;
    /** Running on a declared port with no usable pid record, picked up by that port. */
    std::vector<std::string> adopted_by_port;
};

/** PortAdoptionDeps. Any of them may throw; a throw affects only the step it belongs to. */
struct PortAdoptionDeps {
    std::function<std::vector<PortListener>()> listeners;
    std::function<bool(long long)> is_alive;
    std::function<std::optional<Identity>(long long)> identity;
    std::function<void(const std::string&, const Identity&)> adopt;
    std::function<bool(const std::string&)> managed;
    std::function<bool(long long)> pid_managed;
    std::function<void(const std::string&, const Identity&)> persist;
    /** Name and command line, to leave container forwarders out; may be empty. */
    std::function<std::optional<ProcessDescription>(long long)> describe;
    /** Warnings Node logs (no secret values). */
    std::function<void(const std::string&)> warn;
    /** runtime native: the live pid's executable path (process_executable_path); empty = unreadable. */
    std::function<std::optional<std::string>(long long)> executable;
    /** runtime native: records the adopted executable (service_instances.extra.executable). */
    std::function<void(const std::string&, const std::string&)> persist_executable;
};

/**
 * runtime native ownership (process/native_exec.hpp): the live pid runs the declared executable,
 * and the recorded one when a record exists. Always true for other runtimes.
 */
bool native_owner_matches(const lapilli::Json& service, long long pid, const std::optional<std::string>& recorded,
                          const std::function<std::optional<std::string>(long long)>& executable);

/** adoptDeclaredPortOwners. */
void adopt_declared_port_owners(const lapilli::Json& catalog, const std::set<std::string>& process_codes,
                                ReconcileResult& result, const PortAdoptionDeps& deps);

/** The OS-backed deps over a registry and the DB (DEFAULT_PORT_ADOPTION_DEPS). */
PortAdoptionDeps default_port_adoption_deps(ProcessRegistry& registry, db::Database& database);

/** reconcileProcesses: the persisted rows first, then the declared ports. */
ReconcileResult reconcile_processes(const lapilli::Json& catalog, ProcessRegistry& registry, db::Database& database,
                                    const PortAdoptionDeps& deps);

} // namespace excubitor::process
