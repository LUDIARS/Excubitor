// Domain: local-control
// configureServiceRunnerEnvironment (src/service-runner-args.ts): the supervisor's own arguments.
// Only --service-name=<A-Z a-z 0-9 _ . -> and --port=<1..65535> are accepted, each at most once;
// a configured EXCUBITOR_SERVICE_NAME is checked too. The durable supervisor always runs in
// service mode with safe mode off, whatever the inherited environment says.
#pragma once
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::supervisor {

/**
 * The variables to set, in order (EXCUBITOR_SERVICE_NAME and EXCUBITOR_PORT when given, then
 * EXCUBITOR_SERVICE_MODE=1 and EXCUBITOR_SAFE_MODE=0). Throws std::invalid_argument with Node's message.
 */
std::vector<std::pair<std::string, std::string>> service_runner_environment(
    const std::vector<std::string>& args, const std::optional<std::string>& configured_service_name);

} // namespace excubitor::supervisor
