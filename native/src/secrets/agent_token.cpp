// Domain: secrets
#include "secrets/agent_token.hpp"

#include "common/node_path.hpp"
#include "common/private_file.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/service_agent_token.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

namespace excubitor::secrets {

namespace {

using lapilli::Json;

/** The trimmed text; empty when there is none. */
std::string read_token(const std::string& path) {
    constexpr std::size_t kMaxBytes = 64 * 1024;
    return lapilli::text::js_trim(lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxBytes).bytes);
}

/** Stores `token` unless the file holds one by now; the one that counts from here on. Throws when it cannot be written. */
std::string store_token(const std::string& path, const std::string& token) {
    if (create_private_file(path, token)) return token;
    if (std::string theirs = read_token(path); !theirs.empty()) return theirs;
    replace_private_file(path, token);
    return token;
}

} // namespace

std::string agent_token_path(const env::Reader& env) {
    const std::string given = env.get("EXCUBITOR_AGENT_TOKEN_PATH").value_or("");
    return given.empty() ? node_path::join(excubitor_config_dir(env), "secret-agent.token") : given;
}

std::string load_or_create_agent_token(const env::Reader& env,
                                       const std::function<void(int level, const std::string& message, const Json& fields)>& log) {
    const std::string given = env.get("EXCUBITOR_AGENT_TOKEN").value_or("");
    if (looks_like_service_agent_token(given)) {
        log(40, "EXCUBITOR_AGENT_TOKEN holds a service-scoped token; ignoring it as the legacy shared token", Json::object());
    } else if (!given.empty()) {
        return given;
    }
    const std::string path = agent_token_path(env);
    if (std::string token = read_token(path); !token.empty()) return token;
    std::string token = lapilli::crypto::random_hex(32);
    try {
        token = store_token(path, token);
        log(30, "generated secret-agent token", Json{{"path", path}});
    } catch (const std::exception& error) {
        log(40, "failed to persist agent token (using in-memory)", Json{{"err", error.what()}});
    }
    return token;
}

std::string mesh_token_path(const env::Reader& env) {
    const std::string given = env.get("EXCUBITOR_MESH_TOKEN_PATH").value_or("");
    return given.empty() ? node_path::join(excubitor_config_dir(env), "mesh.token") : given;
}

std::string read_mesh_token(const env::Reader& env) {
    if (std::string given = env.get("EXCUBITOR_MESH_TOKEN").value_or(""); !given.empty()) return given;
    return read_token(mesh_token_path(env));
}

std::string load_or_create_mesh_token(const env::Reader& env, const std::string& agent_token,
                                      const std::function<void(int level, const std::string& message, const Json& fields)>& log) {
    if (std::string existing = read_mesh_token(env); !existing.empty()) return existing;
    const std::string path = mesh_token_path(env);
    std::string token = agent_token;
    try {
        token = store_token(path, token);
        log(40, "mesh token initialised from the legacy shared agent token; rotate it after peers are updated", Json{{"path", path}});
    } catch (const std::exception& error) {
        log(40, "failed to persist mesh token (using in-memory)", Json{{"err", error.what()}});
    }
    return token;
}

} // namespace excubitor::secrets
