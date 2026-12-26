// Domain: operator-cli
// The jobs a scheduled task runs, which look at packages and tell what is new:
//   ex-native ergo-watch [--deliver] [--json] [--config <path>] [--state <dir>]      (src/update/ergo-watch/cli.ts)
//   ex-native package-audit [--json] [--discord] [--local-only|--global-only] ...     (src/update/package-audit/cli.ts)
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace excubitor::cli {

/** The exit code; nullopt when args[0] is none of these. */
std::optional<int> run_watch_command(const std::vector<std::string>& args);

} // namespace excubitor::cli
