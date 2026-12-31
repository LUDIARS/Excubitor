// Domain: local-control
// activateInstalledSupervisor() (src/local-control/supervisor-service-activation.ts): ask the OS
// service manager to start the installed supervisor. Never spawns the supervisor itself.
//   Windows: schtasks /Run /TN <name>; on failure tell an installed-but-failing task, a missing
//            task and a legacy Windows Service (which is deliberately not started) apart.
//   Linux:   systemctl --user start <name>.service
//   macOS:   launchctl print system/<label> (boot daemon) or kickstart -k gui/<uid>/<label>,
//            falling back to `launchctl start <label>`.
#pragma once

#include "common/env.hpp"

#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::local_control {

/** Runs a command; throws std::runtime_error("<command> failed (code=<code>)") when it fails. */
using CommandRunner = std::function<void(const std::string& command, const std::vector<std::string>& args)>;

/** The real runner (no window, 10 s deadline). */
void run_supervisor_command(const std::string& command, const std::vector<std::string>& args);

// (not `linux`: GNU mode predefines it as a macro)
enum class Platform { windows, linux_os, darwin, other };
Platform current_platform() noexcept;

struct ActivationContext {
    Platform platform = current_platform();
    const env::Reader* env = &env::process_reader();
    long uid = env::current_uid();
    std::function<bool(const std::string&)> exists;  // default: the filesystem
    CommandRunner run = run_supervisor_command;
};

/** Throws std::runtime_error with the Node message when the service manager cannot start it. */
void activate_installed_supervisor(const ActivationContext& context);

/** "com.ludiars.<name>". */
std::string launchd_label(const std::string& service_name);

} // namespace excubitor::local_control
