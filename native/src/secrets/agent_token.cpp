#include "secrets/agent_token.hpp"

#include "common/node_path.hpp"
#include "common/private_file.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/service_agent_token.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

namespace excubitor::secrets {

using lapilli::Json;

std::string agent_token_path(const env::Reader& env) {
    const std::string given = env.get("EXCUBITOR_AGENT_TOKEN_PATH").value_or("");
    return given.empty() ? node_path::join(excubitor_config_dir(env), "secret-agent.token") : given;
}

std::string load_or_create_agent_token(const env::Reader& env,
                                       const std::function<void(int level, const std::string& message, const Json& fields)>& log) {
    constexpr std::size_t kMaxBytes = 64 * 1024;
    const std::string given = env.get("EXCUBITOR_AGENT_TOKEN").value_or("");
    if (looks_like_service_agent_token(given)) {
        log(40, "EXCUBITOR_AGENT_TOKEN holds a service-scoped token; ignoring it as the legacy shared token", Json::object());
    } else if (!given.empty()) {
        return given;
    }
    const std::string path = agent_token_path(env);
    const auto read_token = [&path] { return lapilli::text::js_trim(lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxBytes).bytes); };
    if (std::string token = read_token(); !token.empty()) return token;
    std::string token = lapilli::crypto::random_hex(32);
    try {
        if (!create_private_file(path, token)) {
            // Another process made it just now, or it is empty.
            if (std::string theirs = read_token(); !theirs.empty()) return theirs;
            replace_private_file(path, token);
        }
        log(30, "generated secret-agent token", Json{{"path", path}});
    } catch (const std::exception& error) {
        log(40, "failed to persist agent token (using in-memory)", Json{{"err", error.what()}});
    }
    return token;
}

} // namespace excubitor::secrets
