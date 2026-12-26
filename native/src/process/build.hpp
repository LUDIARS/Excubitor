// Domain: service-startup
// runServiceBuild (process/build.ts): the catalog's build_command, run through the shell before a
// start or restart, with the build-start / build-failed records in the service's process log.
#pragma once

#include "process/process_log.hpp"
#include "process/shell_run.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <functional>
#include <string>

namespace excubitor::process {

inline constexpr std::chrono::milliseconds kServiceBuildTimeout{1'800'000};

struct ServiceBuildResult {
    ShellResult result;
    std::string command;
    bool skipped = false;
};

struct BuildDeps {
    std::function<ShellResult(const std::string& command, const std::string& cwd, std::chrono::milliseconds timeout)>
        run = run_shell;
    std::function<void(const std::string& code, const LifecycleEvent& event)> record = [](const std::string&,
                                                                                         const LifecycleEvent&) {};
    /** process.cwd(). */
    std::string process_cwd;
};

/** buildCwd: cwd, else the start_script's directory, else the exec's directory, else process.cwd(). */
std::string build_cwd(const lapilli::Json& service, const std::string& process_cwd);

ServiceBuildResult run_service_build(const lapilli::Json& service, const std::string& reason, const BuildDeps& deps);

} // namespace excubitor::process
