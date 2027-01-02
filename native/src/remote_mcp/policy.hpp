// Domain: mcp-server
// What a remote caller may do (policy.ts, scopes.ts): the scopes of a connection and the allow list of the config. What is not written is
// refused; Excubitor itself (excubitor*) and cloudflared are refused whatever is written.
#pragma once

#include "remote_mcp/config.hpp"

#include <optional>
#include <string>
#include <vector>

namespace excubitor::remote_mcp {

/** excubitor.read / excubitor.control / excubitor.spawn */
const std::vector<std::string>& all_scopes();
/** The asked scopes without doubles; all of them when none is asked, nullopt when one is unknown. */
std::optional<std::vector<std::string>> requested_scopes(const std::optional<std::string>& text);
/** `kind` is read / control / spawn. */
bool has_scope(const std::vector<std::string>& granted, const std::string& kind);

std::vector<std::string> allowed_actions(const Config& config, const std::string& code);
/** nullopt: allowed. Else service_always_denied / service_not_in_allowlist / action_not_in_allowlist. */
std::optional<std::string> control_refusal(const Config& config, const std::string& code, const std::string& action);
/** nullopt: allowed. Else template_not_in_allowlist / project_not_in_allowlist. */
std::optional<std::string> spawn_refusal(const Config& config, const std::string& spawn_template, const std::string& project);
/** Whether any service at all may be given `action`. */
bool ever_allowed(const Config& config, const std::string& action);

} // namespace excubitor::remote_mcp
