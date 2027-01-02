// Domain: secrets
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

/** EXCUBITOR_MESH_TOKEN_PATH, else <config dir>/mesh.token. */
std::string mesh_token_path(const env::Reader& env);

/** Existing environment or file token only. Empty when absent. */
std::string read_mesh_token(const env::Reader& env);

/**
 * getOrCreateMeshToken (src/federation/mesh-token.ts): EXCUBITOR_MESH_TOKEN, else the text of mesh.token. It is
 * made from `agent_token` when it is missing, so that the peers that knew the old common token still get in.
 */
std::string load_or_create_mesh_token(const env::Reader& env, const std::string& agent_token,
                                      const std::function<void(int level, const std::string& message, const lapilli::Json& fields)>& log);

} // namespace excubitor::secrets
