// Domain: local-control
// excubitorctl (src/local-control/cli.ts):
//   excubitorctl service <code> <start|stop|restart|status|kill-port|claude-port-fix> [--port=<n>] [--json]
//   excubitorctl excubitor <start|stop|restart|status> [--json]
// Exit codes: 0 ok, 1 failed (or client error), 2 usage. With --json, stdout carries exactly one
// JSON line (the protocol response, or {"ok":false,"error":{"code":"CLIENT_ERROR",...}}).
#pragma once

#include "local_control/protocol.hpp"

#include <functional>
#include <string>
#include <vector>

namespace excubitor::local_control {

struct CtlDependencies {
    /** requestLocalControl(): throws std::exception on a client failure. */
    std::function<Json(const RequestInput&)> request;
    /** ensureLocalControlSupervisor(): throws std::exception when unreachable. */
    std::function<void()> ensure_supervisor;
};

struct CtlResult {
    int exit_code = 0;
    std::string out;
    std::string err;
};

/** The real dependencies (process environment, endpoint, OS service manager). */
CtlDependencies default_ctl_dependencies();

CtlResult run_excubitorctl(const std::vector<std::string>& argv, const CtlDependencies& dependencies);

} // namespace excubitor::local_control
