// Domain: federation
// This node's side of the mesh put together for one executable: the known peers, the signed requests to them,
// and the Vault values a site PC gets from the head office.
#pragma once

#include "daily/discord_queue.hpp"
#include "federation/mesh_client.hpp"
#include "vault/vault_inject.hpp"

#include <functional>
#include <mutex>
#include <string>

namespace excubitor::federation {

class MeshNode {
public:
    using Log = std::function<void(const std::string& logger, int level, const std::string& message, const Json& fields)>;
    using Fetch = std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>;

    /** `database` has the schema already. */
    MeshNode(const env::Reader& env, db::SharedDatabase& database, Log log, Fetch fetch = lapilli::http::fetch);

    PeerStore& peers() { return peers_; }
    const MeshClient& client() const { return client_; }
    daily::DiscordQueue& discord() { return discord_; }
    /** getOrCreateMeshToken, once. */
    const std::string& mesh_token();
    /** For ServiceEnv and /api/v1/secrets/resolve; usable while this object lives. */
    vault::VaultSource vault_source();
    void stop() { discord_.stop(); }

private:
    const env::Reader& env_;
    Log log_;
    PeerStore peers_;
    std::once_flag token_once_;
    std::string mesh_token_;
    daily::DiscordQueue discord_;
    MeshClient client_;
};

} // namespace excubitor::federation
