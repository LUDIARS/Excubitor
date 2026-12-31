// Domain: service-startup
#include "process/port_guard.hpp"

#include <algorithm>
#include <exception>

namespace excubitor::process {
namespace {

std::optional<PortListener> on_port(const std::vector<PortListener>& listeners, long long port) {
    for (const PortListener& listener : listeners) {
        if (listener.port == port) return listener;
    }
    return std::nullopt;
}

std::string join_pids(const std::vector<long long>& pids) {
    std::string out;
    for (long long pid : pids) {
        if (!out.empty()) out += ", ";
        out += std::to_string(pid);
    }
    return out;
}

} // namespace

PortGuardResult clear_declared_port(const std::string& code, std::optional<long long> port,
                                    std::optional<long long> managed_pid, const PortGuardDeps& deps) {
    if (!port) return {};
    const auto occupied = on_port(deps.listeners(), *port);
    if (!occupied || occupied->pids.empty()) return {};
    if (managed_pid && std::find(occupied->pids.begin(), occupied->pids.end(), *managed_pid) != occupied->pids.end()) {
        return {PortGuardResult::Kind::managed, *managed_pid, {}};
    }

    deps.warn("declared port " + std::to_string(*port) + " of " + code + " is held by an unmanaged process (pid " +
              join_pids(occupied->pids) + "); stopping it before spawn");
    PortGuardResult result{PortGuardResult::Kind::reclaimed, 0, {}};
    for (long long pid : occupied->pids) {
        try {
            deps.kill(pid);
            result.stopped_pids.push_back(pid);
        } catch (const std::exception& error) {
            // A holder that survives is caught by the release wait below (fail closed there).
            deps.warn("failed to stop the port holder pid " + std::to_string(pid) + ": " + error.what());
        }
    }

    // The kill can take effect asynchronously: wait for the release, or "stopped it, still EADDRINUSE".
    const auto deadline = std::chrono::steady_clock::now() + deps.timeout;
    while (true) {
        const auto still = on_port(deps.listeners(), *port);
        if (!still || still->pids.empty()) return result;
        if (std::chrono::steady_clock::now() >= deadline) {
            throw PortGuardError("service " + code + ": port " + std::to_string(*port) + " is still held by pid " +
                                 join_pids(still->pids) + " after stopping it");
        }
        deps.sleep(deps.interval);
    }
}

} // namespace excubitor::process
