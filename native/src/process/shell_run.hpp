// Domain: service-startup
// execCapture(command, [], cwd, timeout, shell = true) (shared/exec.ts): one command line run
// through the shell, stdout and stderr collected (decoded as UTF-8, broken bytes replaced).
//   Windows: `<ComSpec> /d /s /c "<command>"`, as Node's spawn({ shell: true }) builds it.
//            The child runs in a Job Object; at the deadline the whole job is terminated
//            (Node runs `taskkill /T /F`).
//   POSIX:   `/bin/sh -c <command>`; at the deadline SIGTERM goes to the command's
//            own process group on Linux and to the child on other POSIX systems.
// Lapilli's process::run never uses a shell on purpose; the services' build_command needs one.
#pragma once

#include <chrono>
#include <optional>
#include <string>

namespace excubitor::process {

struct ShellResult {
    bool ok = false;
    /** The exit code; nullopt on a timeout, a spawn failure or a signal. */
    std::optional<long long> code;
    std::string stdout_text;
    std::string stderr_text;
    bool timed_out = false;
};

ShellResult run_shell(const std::string& command, const std::string& cwd, std::chrono::milliseconds timeout);

/** The Windows command line Node builds for a shell spawn (exposed for tests). */
std::string windows_shell_command_line(const std::string& comspec, const std::string& command);

} // namespace excubitor::process
