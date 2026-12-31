// Domain: startup-preflight
// Whether a service's environment could be built: the required names against where each may come from
// (process::env_requirements, the same definition the start uses) and the Vault bindings.
// @spec spec/feature/startup-preflight.md
#pragma once

#include "common/env.hpp"
#include "preflight/report.hpp"
#include "secrets/config_store.hpp"
#include "vault/vault.hpp"

namespace excubitor::preflight {

struct EnvSources {
    const env::Reader& env;
    secrets::ConfigStore& config;
    const vault::Vault& vault;
    /** process::provided_env of this catalog: what a start hands every service. */
    const Json& provided;
};

/** config.runtime, settings.public, env.*, vault.* and launch.credential. No value reaches `out`. */
void check_env(const Json& service, const EnvSources& sources, Checks& out);

} // namespace excubitor::preflight
