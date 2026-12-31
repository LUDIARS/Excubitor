// Domain: startup-preflight
// The declared ports against one reading of the machine's listeners. A listing that could not be read
// is `unknown`, never "free".
// @spec spec/feature/startup-preflight.md
#pragma once

#include "preflight/report.hpp"
#include "process/listeners.hpp"

#include <functional>
#include <optional>
#include <vector>

namespace excubitor::preflight {

struct PortView {
    /** nullopt: the listing could not be read. */
    std::optional<std::vector<process::PortListener>> listeners;
    /** Docker Desktop, OrbStack, ...: a holder whose stop would take every container down. */
    std::function<bool(long long pid)> is_container_forwarder;
};

/** The machine's listeners. `own_port` (the backend's, else 0) must be among them to trust the listing. */
PortView read_ports(int own_port);

/** port.in_use for each port the service declares. */
void check_ports(const Json& service, const PortView& ports, Checks& out);

/** port.declared: the service's ports that another enabled service of the catalog also declares. */
void check_declared_ports(const Json& service, const Json& services, Checks& out);

/** Whether any declared port has a listener; nullopt without a declared port or a listing. */
std::optional<bool> is_listening(const Json& service, const PortView& ports);

} // namespace excubitor::preflight
