// The shared secret-agent token (src/secrets/agent-token.ts), from before every service had its own:
// EXCUBITOR_AGENT_TOKEN, else the text of secret-agent.token, which is made when it is missing.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <string>

namespace excubitor::secrets {

/** EXCUBITOR_AGENT_TOKEN_PATH, else <config dir>/secret-agent.token. */
std::string agent_token_path(const env::Reader& env);

/** getOrCreateAgentToken. When the file cannot be written, the token lives as long as this process. */
std::string load_or_create_agent_token(const env::Reader& env,
                                       const std::function<void(int level, const std::string& message, const lapilli::Json& fields)>& log);

} // namespace excubitor::secrets
