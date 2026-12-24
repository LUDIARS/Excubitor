// Domain: http-api
// The version the running Excubitor names (src/shared/build-version.ts, publishExcubitorRuntimeVersion
// in src/index.ts and selfReportedVersion in src/process/service-version.ts).
//   build version    <major>.<minor> of the catalog's project_versions, patch = the build number of the
//                    environment, else `git rev-list --count HEAD`, else 0
//   runtime version  the build version, or 0.0.0+unversioned when the catalog names none. Taken once at
//                    startup: a newer checkout on disk must not make the old process claim it.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::backend {

/** `git <args>` in the checkout: trimmed stdout, or nullopt when it failed (5 s deadline). */
using GitRunner = std::function<std::optional<std::string>(const std::vector<std::string>& args, const std::string& cwd)>;

/** The real runner (GIT_OPTIONAL_LOCKS=0, no window, no shell). */
std::optional<std::string> run_git(const std::vector<std::string>& args, const std::string& cwd);

/** resolveBuildVersion(catalog, projectCode, cwd): the BuildVersionInfo object, or null. */
lapilli::Json resolve_build_version(const lapilli::Json& catalog, const std::string& project_code, const std::string& cwd,
                                    const env::Reader& env, const GitRunner& git = run_git);

/** What publishExcubitorRuntimeVersion puts in EXCUBITOR_SERVICE_VERSION for this build version. */
std::string runtime_version_of(const lapilli::Json& build_version);

} // namespace excubitor::backend
