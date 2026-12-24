// Domain: local-control
// @spec Local control operations and test plan
#include "local_control/activation.hpp"

#include "lapilli/process.hpp"
#include "local_control/endpoint.hpp"

#include <filesystem>

namespace excubitor::local_control {
namespace {

using std::runtime_error;

void run_or_throw(const CommandRunner& run, const std::string& command, const std::vector<std::string>& args,
                  const std::string& message) {
    try {
        run(command, args);
    } catch (const std::exception&) {
        throw runtime_error(message);
    }
}

bool succeeds(const CommandRunner& run, const std::string& command, const std::vector<std::string>& args) {
    try {
        run(command, args);
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

void activate_windows(const std::string& name, const CommandRunner& run) {
    if (succeeds(run, "schtasks.exe", {"/Run", "/TN", name})) return;
    if (succeeds(run, "schtasks.exe", {"/Query", "/TN", name})) {
        throw runtime_error("Windows per-user scheduled task '" + name + "' is installed but could not be started");
    }
    // Deliberately do not start a legacy Windows Service/NSSM service: it runs at another integrity
    // level, so its pipe namespace differs and two local-control owners could coexist.
    if (!succeeds(run, "sc.exe", {"query", name})) {
        throw runtime_error("Windows per-user scheduled task '" + name + "' is not installed or could not be started");
    }
    throw runtime_error("Legacy Windows Service/NSSM service '" + name +
                        "' is installed, but it is not a supported local-control owner. "
                        "Run scripts/install-service.ps1 -MigrateLegacyService from an elevated PowerShell to "
                        "migrate it safely; the legacy service was not started.");
}

void activate_launchd(const ActivationContext& context, const std::string& name) {
    const std::string label = launchd_label(name);
    const std::string daemon_plist = "/Library/LaunchDaemons/" + label + ".plist";
    const auto exists = context.exists ? context.exists
                                       : [](const std::string& path) {
                                             std::error_code ignored;
                                             return std::filesystem::exists(path, ignored);
                                         };
    if (exists(daemon_plist)) {
        // kickstart in the system domain needs root; the KeepAlive daemon is relaunched by launchd.
        run_or_throw(context.run, "launchctl", {"print", "system/" + label},
                     "launchd daemon '" + label +
                         "' is not loaded; run 'sudo scripts/install-service.sh --boot' to reinstall it");
        return;
    }
    const std::string target = "gui/" + std::to_string(context.uid) + "/" + label;
    if (succeeds(context.run, "launchctl", {"kickstart", "-k", target})) return;
    // `start` covers LaunchAgents installed by the legacy `launchctl load`.
    run_or_throw(context.run, "launchctl", {"start", label},
                 "launchd agent '" + label + "' is not installed or could not be started");
}

const char* platform_name(Platform platform) {
    switch (platform) {
    case Platform::windows: return "win32";
    case Platform::linux_os: return "linux";
    case Platform::darwin: return "darwin";
    default: break;
    }
#if defined(__FreeBSD__)
    return "freebsd";
#else
    return "unknown";
#endif
}

} // namespace

Platform current_platform() noexcept {
#if defined(_WIN32)
    return Platform::windows;
#elif defined(__APPLE__)
    return Platform::darwin;
#elif defined(__linux__)
    return Platform::linux_os;
#else
    return Platform::other;
#endif
}

std::string launchd_label(const std::string& service_name) { return "com.ludiars." + service_name; }

void run_supervisor_command(const std::string& command, const std::vector<std::string>& args) {
    lapilli::process::Spec spec;
    spec.argv.push_back(command);
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    spec.timeout = std::chrono::seconds(10);
    spec.hide_window = true;
    const lapilli::process::Result result = lapilli::process::run(spec);
    std::string code;
    if (result.spawn_error) code = result.spawn_error->errno_name.empty() ? "unknown" : result.spawn_error->errno_name;
    else if (result.timed_out || result.cancelled || result.signal != 0) code = "unknown";
    else if (result.exit_code != 0) code = std::to_string(result.exit_code);
    else return;
    throw runtime_error(command + " failed (code=" + code + ")");
}

void activate_installed_supervisor(const ActivationContext& context) {
    switch (context.platform) {
    case Platform::windows:
        activate_windows(service_name(*context.env, "Excubitor"), context.run);
        return;
    case Platform::linux_os: {
        const std::string name = service_name(*context.env, "excubitor");
        run_or_throw(context.run, "systemctl", {"--user", "start", name + ".service"},
                     "systemd user service '" + name + ".service' is not installed or could not be started");
        return;
    }
    case Platform::darwin:
        activate_launchd(context, service_name(*context.env, "excubitor"));
        return;
    default:
        throw runtime_error(std::string("automatic supervisor activation is unsupported on platform '") +
                            platform_name(context.platform) + "'");
    }
}

} // namespace excubitor::local_control
