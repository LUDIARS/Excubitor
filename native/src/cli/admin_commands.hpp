// Domain: operator-cli
// The administrator's commands that need no running backend:
//   ex-native agent-token mesh | rotate-mesh | service <code>           (src/secrets/agent-token-cli.ts)
//   ex-native mesh-legacy-monitor status | enable --reason <t> | disable (src/federation/security/legacy-monitor-cli.ts)
//   ex-native release <name|path.yaml> [--version <v>] [--dry-run] ...   (src/release/cli.ts)
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace excubitor::cli {

/** The exit code; nullopt when args[0] is none of these. */
std::optional<int> run_admin_command(const std::vector<std::string>& args);

} // namespace excubitor::cli
