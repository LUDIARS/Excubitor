// Domain: secrets
// normalizeDomainRoot (src/secrets/config-store.ts) and domainRoot() (src/shared/roots.ts):
// EXCUBITOR_DOMAIN_ROOT, else the setting saved in config.enc, else "".
#pragma once

#include "common/env.hpp"

#include <string>

namespace excubitor::secrets {

class ConfigStore;

/** ".example.com" (or "localhost"). Throws std::invalid_argument with Node's message. */
std::string normalize_domain_root(const std::string& input);

/** domainRoot(): throws std::invalid_argument when EXCUBITOR_DOMAIN_ROOT is set but invalid. */
std::string domain_root(const env::Reader& env, ConfigStore& config);

} // namespace excubitor::secrets
