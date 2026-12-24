// Domain: service-startup
// port-guard.ts: before a spawn, whoever holds the service's declared port is checked. An
// unmanaged holder is a lost earlier instance (neco 2026-08-04): it is stopped and the port's
// release is awaited, so a restart always replaces the process instead of failing with
// EADDRINUSE while the old code keeps serving.
#pragma once

#include "process/listeners.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::process {

struct PortGuardDeps {
    /** treeKill. */
    std::function<void(long long)> kill;
    std::function<std::vector<PortListener>()> listeners;
    std::function<void(std::chrono::milliseconds)> sleep;
    std::chrono::milliseconds timeout{10000};
    std::chrono::milliseconds interval{250};
    std::function<void(const std::string&)> warn = [](const std::string&) {};
};

struct PortGuardResult {
    enum class Kind { free, managed, reclaimed };
    Kind kind = Kind::free;
    /** managed: the managed pid holding it. */
    long long pid = 0;
    /** reclaimed: the holders that were stopped. */
    std::vector<long long> stopped_pids;
};

class PortGuardError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** clearDeclaredPort. Throws PortGuardError when the port is still held after the timeout. */
PortGuardResult clear_declared_port(const std::string& code, std::optional<long long> port,
                                    std::optional<long long> managed_pid, const PortGuardDeps& deps);

} // namespace excubitor::process
