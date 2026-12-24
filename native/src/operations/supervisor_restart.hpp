// Domain: federation
// Restarting the installed supervisor through the operating system's service manager
// (src/local-control/supervisor-service-restart.ts, windows-supervisor-restart.ts, launchd-job.ts):
//   Windows  one hidden PowerShell that stops the per-user scheduled task, waits for the old supervisor to be gone,
//            and starts the task again
//   Linux    systemctl --user restart, of a KillMode=process unit only (services must survive)
//   macOS    launchctl kickstart, or SIGTERM to a boot-time daemon that launchd keeps alive
// A second supervisor is never started from here.
#pragma once

#include "common/env.hpp"
#include "local_control/activation.hpp"
#include "supervisor/supervisor_version.hpp"

#include <functional>
#include <string>
#include <vector>

namespace excubitor::operations {

struct RestartCommand {
    std::string command;
    std::vector<std::string> args;
};

struct RestartContext {
    local_control::Platform platform = local_control::current_platform();
    const env::Reader* env = &env::process_reader();
    long uid = env::current_uid();
    std::string user_name;
    std::string home;
    /** The command's output. Throws when it fails. */
    std::function<std::string(const std::string& command, const std::vector<std::string>& args)> run;
    /** A file's text, or nullopt. */
    std::function<std::optional<std::string>(const std::string& path)> read_file;
};
RestartContext real_restart_context();

/** planSupervisorRestart: checks that the service manager runs exactly this supervisor. Throws std::runtime_error. */
RestartCommand plan_supervisor_restart(const supervisor::SupervisorGeneration& generation, const RestartContext& context);

/** windowsSupervisorRestartScript */
std::string windows_restart_script(const std::string& task_name, long long supervisor_pid);

} // namespace excubitor::operations
