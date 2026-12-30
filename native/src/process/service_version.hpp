// Domain: service-startup
// EXCUBITOR_SERVICE_VERSION (src/process/service-version.ts): the version in the checkout's
// package.json, else 0.0.0+<12-character git hash>, else 0.0.0+unversioned. The checkout is
// cwd, or the directory of compose_file / exec / start_script.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>

namespace excubitor::process {

using Json = lapilli::Json;

/** resolveServiceRuntimeVersion(svc).value */
std::string service_runtime_version(const Json& service);

/** serviceVersionDirectory: the checkout the version comes from. */
std::optional<std::string> version_directory(const Json& service);

/** normalizedVersionComponent: trimmed, non-empty, no control / line-separator characters. */
std::optional<std::string> normalized_version_component(const Json& value);

} // namespace excubitor::process
