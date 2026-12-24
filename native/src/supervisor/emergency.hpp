// Domain: local-control
// ops/emergency.ts: the emergency actions on a service's port. 3c-1 has kill-port (end whatever
// listens on one of the service's declared ports; tailscaled forwarding a tailscale_serve
// service is left alone). 3c-3 adds claude-port-fix: `claude -p` in the service's directory with
// a prompt that allows only stopping what occupies the service's port (120 s, then the tree is
// killed).
#pragma once

#include "process/listeners.hpp"
#include "supervisor/control_result.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::supervisor {

using lapilli::Json;

/** EmergencyResult before bounding (boundEmergencyResult). */
struct EmergencyResult {
    bool ok = false;
    std::string action;
    std::string code;
    std::optional<long long> port;
    std::vector<long long> pids;
    std::string stdout_text;
    std::string stderr_text;
    std::optional<std::string> prompt;
};

/** One kill command's outcome (execCapture). */
struct KillOutcome {
    bool ok = false;
    std::string stdout_text;
    std::string stderr_text;
    std::optional<int> exit_code;
};

struct KillPortDeps {
    std::function<std::vector<process::PortListener>()> listeners;
    /** Windows: taskkill /PID <pid> /T /F; POSIX: kill -TERM <pid> (15 s). */
    std::function<KillOutcome(long long pid)> kill;
};

KillPortDeps default_kill_port_deps();

/** killServicePort. */
EmergencyResult kill_service_port(const Json& service, std::optional<long long> port_override, const KillPortDeps& deps);

struct ClaudeCliDeps {
    /** lapilli::process::run when empty. */
    CommandRunner run;
    /** CLAUDE_CLI_PATH, else `claude`. */
    std::string cli = "claude";
    /** CLAUDE_CODE_GIT_BASH_PATH for the CLI (autoFixConfig.claudeBashPath). */
    std::string bash_path;
    /** process.cwd(): the directory when the service has neither cwd nor compose_file. */
    std::string process_cwd = ".";
};

/** The CLI and the bash path from the environment (auto_fix/config.ts). */
ClaudeCliDeps default_claude_cli_deps();

/** buildPortFixPrompt. `catalog` is the CatalogSchema output (its `services`). */
std::string build_port_fix_prompt(const Json& catalog, const Json& service, const std::optional<std::string>& extra_prompt);

/** runClaudePortFix. */
EmergencyResult run_claude_port_fix(const Json& catalog, const Json& service, const std::optional<std::string>& extra_prompt,
                                    const ClaudeCliDeps& deps);

/** boundEmergencyResult, as the `value` of an emergency-result payload. */
Json bound_emergency_result(const EmergencyResult& result);

} // namespace excubitor::supervisor
