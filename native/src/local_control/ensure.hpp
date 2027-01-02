// Domain: local-control
// ensureLocalControlSupervisor() (src/local-control/ensure-supervisor.ts): before a mutating CLI
// command, probe the supervisor (status, 500 ms); when absent ask the OS service manager to start
// it, then probe every 100 ms for up to 15 s.
#pragma once

#include <chrono>
#include <functional>

namespace excubitor::local_control {

struct EnsureOptions {
    std::chrono::milliseconds startup_timeout{15000};
    std::chrono::milliseconds probe_interval{100};
    std::function<bool()> probe;     // default: a status request with a 500 ms timeout
    std::function<void()> activate;  // default: activate_installed_supervisor()
    std::function<void(std::chrono::milliseconds)> sleep;
};

/** Throws std::runtime_error with the Node message when the supervisor cannot be reached. */
void ensure_local_control_supervisor(const EnsureOptions& options = {});

} // namespace excubitor::local_control
