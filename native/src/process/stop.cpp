// Domain: service-startup
#include "process/stop.hpp"

#include "process/instances.hpp"
#include "process/terminate.hpp"

namespace excubitor::process {

StopDeps default_stop_deps(db::Database& database) {
    StopDeps deps;
    deps.verify = [](long long pid, EpochMs started_at) -> std::optional<Identity> {
        const IdentityCheck check = check_identity(pid, started_at);
        if (check.result != IdentityCheck::Result::ok) return std::nullopt;
        return check.identity;
    };
    deps.is_alive = [](long long pid) { return is_pid_alive(pid); };
    deps.tree_kill = [](long long pid) { tree_kill(pid); };
    deps.record = [&database](const std::string& code, const std::string& state, std::optional<long long> exit_code) {
        update_instance_status(database, code, state, std::nullopt, exit_code);
    };
    return deps;
}

bool kill_service(ProcessRegistry& registry, const std::string& code, const StopDeps& deps) {
    const bool canceled_restart = registry.mark_stopped(code);
    const auto adopted = registry.adopted_identity(code);
    if (!adopted) return canceled_restart;

    // An adopted process has no child handle: it is stopped by pid, once that pid is ours again.
    const auto verified = deps.verify(adopted->pid, adopted->started_at);
    if (!verified) {
        registry.forget(code);
        const bool alive = deps.is_alive(adopted->pid);
        deps.record(code, alive ? "crashed" : "stopped", std::nullopt);
        if (!alive) return true;
        throw StopError("refusing to stop stale or unverified adopted process " + code +
                        " pid=" + std::to_string(adopted->pid));
    }
    try {
        deps.tree_kill(adopted->pid);
    } catch (const std::exception& error) {
        throw StopError(error.what());
    }
    registry.forget(code);
    deps.record(code, "stopped", 0);
    return true;
}

} // namespace excubitor::process
