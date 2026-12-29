// Domain: session-run
// The runner's way to Cc and to its product's health, over HTTP. One try each; when to try again is the runner's to decide.
#pragma once

#include "session_run/runner.hpp"

#include <string>

namespace excubitor::session_run {

/** `cc_url` as parse_config left it: no path, no trailing '/'. */
CcAnswer post_to_cc(const std::string& cc_url, const std::string& path, const std::string& bearer, const std::string& body);

HealthSeen see_health(const std::string& url);

} // namespace excubitor::session_run
