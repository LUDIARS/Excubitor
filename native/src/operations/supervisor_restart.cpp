// Domain: federation
#include "operations/supervisor_restart.hpp"

#include "process/exec_capture.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>
#include <regex>
#include <stdexcept>

#ifndef _WIN32
#include <pwd.h>
#endif

namespace excubitor::operations {
namespace {

using local_control::Platform;
using std::runtime_error;

bool is_service_name(const std::string& name) {
    const auto letter = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); };
    return !name.empty() && letter(name.front()) &&
           std::all_of(name.begin(), name.end(), [&](char c) { return letter(c) || c == '_' || c == '.' || c == '-'; });
}

std::string run_os_command(const std::string& command, const std::vector<std::string>& args) {
    const auto result = process::exec_capture(command, args, lapilli::fs::to_utf8(std::filesystem::current_path()), std::chrono::seconds(60));
    if (!result.ok) throw runtime_error(command + " failed; inspect the installed Excubitor OS service");
    return lapilli::text::js_trim(result.stdout_text);
}

/** PowerShell takes UTF-16LE in base64; the script is plain ASCII. */
std::string encoded_command(const std::string& script) {
    std::string wide;
    wide.reserve(script.size() * 2);
    for (const char c : script) {
        wide += c;
        wide += '\0';
    }
    return lapilli::crypto::base64_encode(wide);
}

RestartCommand plan_systemd(const std::string& name, long long pid, const RestartContext& context) {
    const std::string unit = name + ".service";
    const auto show = [&](const std::string& property) { return context.run("systemctl", {"--user", "show", unit, "--property=" + property, "--value"}); };
    if (show("KillMode") != "process" || show("MainPID") != std::to_string(pid)) {
        throw runtime_error("Expected the current supervisor in a KillMode=process systemd user service");
    }
    return {"systemctl", {"--user", "restart", unit}};
}

RestartCommand plan_launchd(const std::string& name, long long pid, const RestartContext& context) {
    const std::string label = local_control::launchd_label(name);
    const auto daemon = context.read_file("/Library/LaunchDaemons/" + label + ".plist");
    const auto plist = daemon ? daemon : context.read_file(context.home + "/Library/LaunchAgents/" + label + ".plist");
    if (!plist) throw runtime_error("launchd job '" + label + "' is not installed");
    const std::string target = daemon ? "system/" + label : "gui/" + std::to_string(context.uid) + "/" + label;
    const std::string detail = "\n" + context.run("launchctl", {"print", target}) + "\n";
    if (!std::regex_search(*plist, std::regex("<key>AbandonProcessGroup</key>\\s*<true\\s*/>"))) {
        throw runtime_error("launchd must preserve managed processes (AbandonProcessGroup)");
    }
    std::smatch running;
    if (!std::regex_search(detail, running, std::regex("\\n\\s*pid = (\\d+)[ \\t]*\\n")) || running[1].str() != std::to_string(pid)) {
        throw runtime_error("launchd supervisor identity mismatch");
    }
    if (!daemon) return {"launchctl", {"kickstart", "-k", target}};
    // The system domain takes no kickstart without root: launchd itself starts the next one once this one is gone.
    if (!std::regex_search(*plist, std::regex("<key>KeepAlive</key>\\s*<true\\s*/>"))) {
        throw runtime_error("launchd daemon must declare KeepAlive to be restarted without root");
    }
    std::smatch user;
    if (!std::regex_search(*plist, user, std::regex("<key>UserName</key>\\s*<string>([^<]*)</string>")) || user[1].str() != context.user_name) {
        throw runtime_error("launchd daemon must run as the current user (UserName)");
    }
    return {"kill", {"-TERM", std::to_string(pid)}};
}

RestartCommand plan_task(const std::string& name, long long pid, const RestartContext& context) {
    // Never a legacy Windows service: the installed per-user task owns the supervisor only.
    (void)context.run("schtasks.exe", {"/Query", "/TN", name});
    return {"powershell.exe", {"-NoProfile", "-NonInteractive", "-EncodedCommand", encoded_command(windows_restart_script(name, pid))}};
}

} // namespace

RestartContext real_restart_context() {
    RestartContext context;
#ifndef _WIN32
    if (const passwd* user = ::getpwuid(::getuid()); user != nullptr) {
        context.user_name = user->pw_name;
        context.home = user->pw_dir;
    }
#endif
    if (const auto home = context.env->get("HOME"); home && !home->empty()) context.home = *home;
    context.run = run_os_command;
    context.read_file = [](const std::string& path) {
        const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(path), 1u << 20);
        return file.status == lapilli::fs::ReadStatus::ok ? std::optional(file.bytes) : std::nullopt;
    };
    return context;
}

RestartCommand plan_supervisor_restart(const supervisor::SupervisorGeneration& generation, const RestartContext& context) {
    std::string name = lapilli::text::js_trim(context.env->get("EXCUBITOR_SERVICE_NAME").value_or(""));
    if (name.empty()) name = context.platform == Platform::windows ? "Excubitor" : "excubitor";
    if (!is_service_name(name)) throw runtime_error("Unsupported OS service name");
    switch (context.platform) {
        case Platform::linux_os: return plan_systemd(name, generation.pid, context);
        case Platform::darwin: return plan_launchd(name, generation.pid, context);
        case Platform::windows: return plan_task(name, generation.pid, context);
        default: throw runtime_error("OS supervisor restart is unsupported on this system");
    }
}

std::string windows_restart_script(const std::string& task_name, long long supervisor_pid) {
    if (!is_service_name(task_name)) throw runtime_error("Unsupported OS service name");
    if (supervisor_pid <= 0) throw runtime_error("Invalid supervisor PID");
    std::string script = R"PS($ErrorActionPreference = 'Stop'
$taskName = '@TASK@'
$limit = 45000
$oldSupervisor = Get-Process -Id @PID@ -ErrorAction Stop
try {
  # The handle comes first: a pid that is given out again must not satisfy the wait.
  $null = $oldSupervisor.Handle
  $task = Get-ScheduledTask -TaskName $taskName -TaskPath '\' -ErrorAction Stop
  if ($task.State -ne 'Running') { throw 'Expected a running Excubitor scheduled task' }
  $stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
  Stop-ScheduledTask -TaskName $taskName -TaskPath '\' -ErrorAction Stop
  # Stopping the task may end its launcher only. After a short grace the old supervisor is ended through the
  # handle taken above, never by pid or name.
  $remaining = $limit - [int]$stopwatch.ElapsedMilliseconds
  if ($remaining -gt 0 -and -not $oldSupervisor.WaitForExit([Math]::Min(5000, $remaining))) {
    # Kill throws when the process ended in between; the wait below decides.
    try { $oldSupervisor.Kill() } catch { }
  }
  $remaining = $limit - [int]$stopwatch.ElapsedMilliseconds
  if ($remaining -le 0 -or -not $oldSupervisor.WaitForExit($remaining)) {
    throw 'Old Excubitor supervisor did not exit; replacement was not started'
  }
  # The scheduler lets go of its instance a little later.
  while ($true) {
    $remaining = $limit - [int]$stopwatch.ElapsedMilliseconds
    if ($remaining -le 0) { throw 'Excubitor scheduled task did not stop; replacement was not started' }
    $task = Get-ScheduledTask -TaskName $taskName -TaskPath '\' -ErrorAction Stop
    if ($task.State -eq 'Ready') { break }
    if ($task.State -ne 'Running') { throw 'Excubitor scheduled task is not ready for restart' }
    Start-Sleep -Milliseconds ([Math]::Min(200, $remaining))
  }
  Start-ScheduledTask -TaskName $taskName -TaskPath '\' -ErrorAction Stop
} finally {
  $oldSupervisor.Dispose()
}
)PS";
    const auto fill = [&script](const std::string& mark, const std::string& value) { script.replace(script.find(mark), mark.size(), value); };
    fill("@TASK@", task_name);
    fill("@PID@", std::to_string(supervisor_pid));
    return script;
}

} // namespace excubitor::operations
