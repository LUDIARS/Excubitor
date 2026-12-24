// Domain: env-management-and-injection
// startup-env.ts: the env keys a service must have before it starts (required_env, the
// infisical.required_env of config.enc or the catalog, requires_secret keys, the Cernere launch
// credential's issuer keys). `infisical.include` is a filter, not a requirement.
#pragma once

#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::process {

class StartupEnvError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/**
 * requiredEnvKeysForService. `infisical` is resolveServiceInfisical(code, svc.infisical):
 * config.enc's service map entry, else the catalog's own (pass nullopt for neither).
 */
std::vector<std::string> required_env_keys(const lapilli::Json& service, const std::optional<lapilli::Json>& infisical);

/** The keys whose value is missing or blank (validateStartupEnv's `missing`). */
std::vector<std::string> missing_env_keys(const std::vector<std::string>& required,
                                          const std::function<std::optional<std::string>(const std::string&)>& env);

/** assertStartupEnv: throws StartupEnvError("service <code> missing required env: A, B"). */
void assert_startup_env(const lapilli::Json& service, const std::optional<lapilli::Json>& infisical,
                        const std::function<std::optional<std::string>(const std::string&)>& env);

} // namespace excubitor::process
