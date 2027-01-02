// Domain: service-startup
// runtime `native`: a service that is its own executable (Conflux's bin/conflux, for one), started
// directly with no shell, no PATH search and no interpreter in between.
//
//   exec       the executable, absolute or relative to `cwd`
//   exec_args  its arguments, passed as they are
//
// The executable must exist, be a regular file and be a real program: on Windows an .exe / .com
// (CreateProcess runs nothing else without a shell), elsewhere a file with an execute bit that does
// not start with "#!". Anything else is a configuration error the preflight reports.
//
// Ownership: the supervisor records the pid, its OS creation time (service_instances.pid /
// started_at) and the executable's absolute path (service_instances.extra.executable). After a
// restart a native service is managed again only when all three still match the live process;
// a declared port is adopted only when its listener runs the declared executable.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>

namespace excubitor::process {

/** The executable's absolute, normalized path: `exec` as it is when absolute, else joined to `cwd`. */
std::string resolve_native_exec(const std::string& cwd, const std::string& exec);

/** resolve_native_exec for a catalog entry with runtime native; nullopt when cwd or exec is missing. */
std::optional<std::string> native_exec_of(const lapilli::Json& service);

/** Why `path` cannot be started directly (the preflight's words), or nullopt when it can. */
std::optional<std::string> native_exec_problem(const std::string& path);

/** The live process's executable path (QueryFullProcessImageName / /proc/<pid>/exe); nullopt when unreadable. */
std::optional<std::string> process_executable_path(long long pid);

/** The same file by path: normalized, separators unified, case-insensitive on Windows. */
bool same_executable_path(const std::string& a, const std::string& b);

} // namespace excubitor::process
