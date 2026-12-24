// Domain: operator-cli
// What an operator or Excubitor starts for the databases of this PC, in place of `npm run local-postgres | garnet-app | test-clusters | pg-backup`
// and of dist/{local-postgres/run-service,garnet-app/run,garnet-test/run,pg-test/run,pg-backup/run}.js. Whatever needs the Vault is asked of the
// running backend, which owns it; no command asks for or prints a password.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace excubitor::cli {

/** `ex-native local-postgres install`, ... ; nullopt when args[0] is none of these. The exit code. */
std::optional<int> run_cluster_command(const std::vector<std::string>& args);

/**
 * `ex-native service <code>`: what the catalog entries pg-local, garnet-app, garnet-test, pg-test and pg-backup run. It ends with 1 when the
 * server does, so that Excubitor starts it again.
 */
int run_cluster_service(const std::string& code);

} // namespace excubitor::cli
