// Domain: startup-preflight
// excubitorctl preflight [<code>...] [--external] [--root=<dir>] [--json]
// Runs in this process, so it also answers while the supervisor and the backend are stopped.
// Exit codes: 0 pass, 1 fail, 2 usage, 3 unknown.
// @spec spec/interface/preflight.md
#pragma once

#include "local_control/ctl.hpp"
#include "preflight/preflight.hpp"

#include <functional>
#include <string>
#include <vector>

namespace excubitor::preflight {

/** `run` receives the request and the absolute Excubitor folder. `args` excludes "preflight" itself. */
local_control::CtlResult run_cli(const std::vector<std::string>& args, const std::string& cwd,
                                 const std::function<Report(const Request&, const std::string& root_dir)>& run);

/** run_cli() with this process's environment. */
local_control::CtlResult run_cli(const std::vector<std::string>& args);

} // namespace excubitor::preflight
