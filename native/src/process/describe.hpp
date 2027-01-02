// Domain: service-startup
// describeProcess (reconcile.ts): a pid's executable name and command line, as the process
// listing (memory/process-sampler.ts listProcesses) reports them. Windows reads the name from the
// process snapshot (Win32_Process.Name) and the command line with NtQueryInformationProcess
// (Win32_Process.CommandLine; "" when it cannot be read); Linux reads /proc/<pid>/comm and
// /proc/<pid>/cmdline; macOS asks ps.
#pragma once

#include <optional>
#include <string>

namespace excubitor::process {

struct ProcessDescription {
    std::optional<std::string> name;
    std::optional<std::string> command_line;
};

/** nullopt when the pid is not in the process list (or the list could not be read). */
std::optional<ProcessDescription> describe_process(long long pid);

#ifdef _WIN32
/** Win32_Process.CommandLine of a live pid; "" when it cannot be read. */
std::string process_command_line(long long pid);
#endif

} // namespace excubitor::process
