// Domain: service-startup
// Starting the service process itself (hidden-console-spawn.ts, and the POSIX child spawn of
// manager.ts):
//   Windows: CreateProcessW with CREATE_NO_WINDOW, so the service owns a console without a window
//            and its console children (git, cmd) open none either (design.md §17.7). stdout and
//            stderr are the process logs opened as shared appends (no lock, design.md §17.4), and
//            only stdin (NUL), stdout and stderr are inherited.
//   POSIX:   fork + setsid (Node's detached: true) with the log files as fd 1 / 2.
// The environment is replaced, not inherited. Nothing is retried or swapped silently: a failure
// throws SpawnError with the OS's reason.
#pragma once

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::process {

using EnvList = std::vector<std::pair<std::string, std::string>>;

class SpawnError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct SpawnRequest {
    std::string command;
    std::vector<std::string> args;
    /** cmd.exe (or /bin/sh) in between, for .cmd / .bat entries. */
    bool shell = false;
    std::optional<std::string> cwd;
    /** The child's whole environment. */
    EnvList env;
    std::string stdout_path;
    std::string stderr_path;
};

/** quoteWindowsArgument: CommandLineToArgvW quoting (libuv's quote_cmd_arg). */
std::string quote_windows_argument(const std::string& value);

struct CreateProcessCommand {
    /** Set only for an absolute path, so CreateProcessW does not search. */
    std::optional<std::string> application_name;
    std::string command_line;
};

/** buildCreateProcessCommand. The shell form is `<comspec> /d /s /c "<command> <args...>"`. */
CreateProcessCommand build_create_process_command(const SpawnRequest& request);

/** The Windows environment block order: names compared upper-cased. */
EnvList sorted_environment(EnvList env);

/** Case-insensitive on Windows, exact elsewhere. */
std::optional<std::string> lookup_env(const EnvList& env, const std::string& name);

/** This process's environment as process.env lists it (Windows per-drive "=C:" entries left out). */
EnvList current_environment();

/** Starts the process and returns its pid. Throws SpawnError. */
long long spawn_service_process(const SpawnRequest& request);

} // namespace excubitor::process
