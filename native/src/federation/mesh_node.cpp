// Domain: federation
#include "federation/mesh_node.hpp"

#include "secrets/agent_token.hpp"
#include "secrets/config_store.hpp"
#include "secrets/master_key.hpp"
#include "vault/vault_source.hpp"

#include <chrono>

namespace excubitor::federation {
namespace {

long long system_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

} // namespace

MeshNode::MeshNode(const env::Reader& env, db::SharedDatabase& database, Log log, Fetch fetch)
    : env_(env), log_(std::move(log)), peers_(database, env),
      discord_({
          [this]() -> std::optional<daily::DiscordConfig> {
              secrets::MasterKeys keys(env_);
              secrets::ConfigStore config(env_, keys);
              return daily::discord_config(env_.get("EXCUBITOR_DISCORD_WEBHOOK_URL"), config.value());
          },
          fetch,
          [this](const std::string& error) { log_("excubitor.vault.fallback", 40, "vault fallback notification failed", Json{{"err", error}}); },
      }),
      client_({&env, local_node_name(env), [this] { return mesh_token(); }, system_now_ms, fetch}) {}

const std::string& MeshNode::mesh_token() {
    std::call_once(token_once_, [this] {
        const auto log = [this](int level, const std::string& message, const Json& fields) { log_("excubitor", level, message, fields); };
        mesh_token_ = secrets::load_or_create_mesh_token(env_, secrets::load_or_create_agent_token(env_, log), log);
    });
    return mesh_token_;
}

vault::VaultSource MeshNode::vault_source() {
    vault::VaultSourceDeps deps;
    deps.peers = &peers_;
    deps.fetch = [this](const RemotePeer& peer, const std::string& service) { return client_.vault_env(peer, service); };
    deps.now_ms = system_now_ms;
    deps.notify = [this](const std::string& message) { discord_.post(message); };
    deps.log = log_;
    return [deps](vault::SharedVault& vault, const std::string& code, bool cache_allowed, const std::string& peer_id) {
        return vault::fetch_from_source(deps, vault, code, cache_allowed, peer_id);
    };
}

} // namespace excubitor::federation
