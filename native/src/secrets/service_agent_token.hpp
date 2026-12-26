// Domain: secrets
// Per-service secret-agent tokens (src/secrets/service-agent-token.ts):
//   exsa1.<code>.<base64url(HMAC-SHA256(HMAC-SHA256(master secret, label), code))>
#pragma once

#include <optional>
#include <string>

namespace excubitor::secrets {

/** /^[a-zA-Z0-9][a-zA-Z0-9_-]{0,127}$/ */
bool is_service_code(const std::string& code);

/** Throws std::invalid_argument("invalid service code for a secret-agent token"). */
std::string service_agent_token(const std::string& code, const std::string& master_secret);

/** The token starts like one of these ("exsa1."); it may still be a wrong one. */
bool looks_like_service_agent_token(const std::string& token);
/** The service code of a right token, compared in constant time. */
std::optional<std::string> verify_service_agent_token(const std::string& token, const std::string& master_secret);

} // namespace excubitor::secrets
