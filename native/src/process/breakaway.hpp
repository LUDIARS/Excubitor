// Domain: service-startup
// Leaving the supervisor's Job Object on Windows (breakaway-spawn.ts / breakaway-launcher.ts,
// design.md §17). The supervisor runs inside the Scheduled Task's job; a service started as its
// child would share that job and die with it. WMI (Win32_Process.Create) creates the process under
// WmiPrvSE instead, outside the job. WMI cannot redirect stdio, so only a short-lived launcher goes
// through it: `<this executable> breakaway-launch` reads its launch spec from the environment
// (EXCUBITOR_BREAKAWAY_SPEC, base64 JSON, never on a command line), starts the real service with
// spawn_service_process, writes the real pid (or the error) to a result file and exits.
// Node passes the same spec through PowerShell's Invoke-CimMethod; here WMI is called over COM.
#pragma once

#include "process/service_spawn.hpp"

#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::process {

inline constexpr char kBreakawaySpecEnv[] = "EXCUBITOR_BREAKAWAY_SPEC";
inline constexpr char kBreakawayLaunchCommand[] = "breakaway-launch";

struct LaunchSpec {
    std::string command;
    std::vector<std::string> args;
    bool shell = false;
    std::optional<std::string> cwd;
    std::string stdout_path;
    std::string stderr_path;
    std::string result_path;
};

/** The spec as Node's launcher reads it (JSON, then base64). */
std::string encode_launch_spec(const LaunchSpec& spec);
/** parseLaunchSpec. Throws std::runtime_error with Node's messages. */
LaunchSpec parse_launch_spec(const std::string& json);

struct LaunchSpecRead {
    LaunchSpec spec;
    /** The launcher's environment without the spec (any case of its name). */
    EnvList child_env;
};
/** readLaunchSpec. */
LaunchSpecRead read_launch_spec(const EnvList& env);

/** writeLaunchResult: `{"pid":N}` or `{"error":"..."}`, through a temporary file and a rename. */
void write_launch_result(const std::string& result_path, std::optional<long long> pid, const std::string& error = {});
/** parseLaunchResult: the pid, or throws with the launcher's reason. */
long long parse_launch_result(const std::string& json);

/** launchBreakawayChild: start, write the result, return the exit code (0 / 1). */
int launch_breakaway_child(const LaunchSpec& spec, const EnvList& child_env,
                           const std::function<long long(const SpawnRequest&)>& start = spawn_service_process);

/** The `breakaway-launch` entry: the spec from this process's environment. */
int run_breakaway_launcher();

/** quoteCommandLineToken: quotes only whitespace; a double quote is refused. */
std::string quote_command_line_token(const std::string& value);

struct WmiCreateResult {
    long long return_value = -1;
    long long pid = 0;
};
/** Win32_Process.Create with ShowWindow=0, CreateFlags=8 (DETACHED_PROCESS) and the environment. */
WmiCreateResult wmi_create_process(const std::string& command_line, const std::optional<std::string>& cwd, const EnvList& env);
/** Win32_Process.Create's ReturnValue in words (Node's CREATE_RETURN_REASONS). */
std::string wmi_return_reason(long long code);

/** This executable's absolute path. */
std::string current_executable_path();

struct BreakawayDeps {
    std::function<WmiCreateResult(const std::string&, const std::optional<std::string>&, const EnvList&)> create =
        wmi_create_process;
    std::function<std::optional<std::string>(const std::string&)> read_result;
    std::function<void(const std::string&)> remove_result;
    std::function<void(std::chrono::milliseconds)> sleep;
    /** Default: `"<this executable>" breakaway-launch`. */
    std::string launcher_command_line;
    /** Default: <stdout log dir>/.breakaway-<random>.json. */
    std::string result_path;
    std::chrono::milliseconds result_timeout{20000};
    std::chrono::milliseconds poll_interval{50};
};

/** The default file / sleep dependencies; spawn_outside_job fills the empty ones from here. */
BreakawayDeps default_breakaway_deps();

/** spawnOutsideJob: the real service's pid. Throws SpawnError; never falls back silently. */
long long spawn_outside_job(const SpawnRequest& request, const BreakawayDeps& deps = {});

} // namespace excubitor::process
