// Domain: startup-preflight
// settings.public: the service's stored public settings against today's policy (Linux native services
// with EXCUBITOR_SETTINGS=1; spec/feature/service-settings.md).
// @spec spec/feature/startup-preflight.md
#pragma once

#include "preflight/env_checks.hpp"
#include "preflight/report.hpp"

namespace excubitor::preflight {

/**
 * The service as the start would see it: with the stored settings that are still allowed. Read
 * without the writer's lock: vault.json is replaced whole, so one read is one generation.
 */
Json with_public_settings(const Json& service, const EnvSources& sources, Checks& out);

} // namespace excubitor::preflight
