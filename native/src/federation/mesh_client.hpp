// Domain: federation
// Requests to the other nodes (src/federation/client.ts, security/client-auth.ts, security/authority.ts): each
// carries this node's proof for exactly that request, and Cernere's token for the action it asks for. A call
// never throws; what went wrong is in the result.
#pragma once

#include "common/env.hpp"
#include "federation/mesh_policy.hpp"
#include "federation/peer_store.hpp"

#include <lapilli/http/client.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <string>

namespace excubitor::federation {

struct PeerCallResult {
    bool ok = false;
    /** Unset: no answer came. */
    std::optional<int> status;
    /** The body as JSON; null when it is none. */
    Json data = nullptr;
    std::optional<std::string> error;
};

struct MeshClientOptions {
    const env::Reader* env = nullptr;
    /** localNodeName() */
    std::string node;
    /** getOrCreateMeshToken() */
    std::function<std::string()> mesh_token;
    std::function<long long()> now_ms;
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch = lapilli::http::fetch;
};

/** localNodeName: EXCUBITOR_NODE_NAME, else the host name. */
std::string local_node_name(const env::Reader& env);

class MeshClient {
public:
    explicit MeshClient(MeshClientOptions options) : options_(std::move(options)) {}

    struct Call {
        std::string method = "GET";
        std::string path;
        /** The Cernere grant it needs; resource "node:self" is the peer itself. */
        std::string action = "monitor";
        std::string resource = "node:self";
        std::string body;
        std::chrono::milliseconds timeout{8000};
        /** `timeout` is for everything, the grant from Cernere included; otherwise only for the peer's answer. */
        bool grant_in_timeout = false;
        std::size_t max_body = 16u << 20;
        /** Cernere gave its permission, and the request goes out now. */
        std::function<void()> authorized = {};
        /** Once true, the peer is not waited for any more. */
        const std::atomic<bool>* cancel = nullptr;
    };
    PeerCallResult call(const RemotePeer& peer, const Call& call) const;
    /** GET /api/v1/federation/health */
    PeerCallResult health(const RemotePeer& peer, std::chrono::milliseconds timeout) const;
    /** fetchVaultEnv: the values of a service this node may have. */
    PeerCallResult vault_env(const RemotePeer& peer, const std::string& service) const;

    struct Download {
        bool ok = false;
        /** The peer has nothing newer. */
        bool up_to_date = false;
        std::optional<int> status;
        std::optional<std::string> error;
    };
    /** downloadBundle: the whole main branch of a repository as a git bundle, into the file `destination`. */
    Download bundle(const RemotePeer& peer, const std::string& repository, const std::string& destination) const;

    /** meshRequestHeaders. Throws MeshError or lapilli::http::FetchError. */
    lapilli::http::Headers request_headers(const RemotePeer& peer, const Call& call) const;
    /** introspectWorkload: what Cernere says about a token now. Throws like request_headers. */
    Json introspect(const MeshConfig& config, const std::string& token) const;
    /** issueWorkloadToken */
    std::string issue_token(const MeshConfig& config, const std::string& audience, const std::string& action, const std::string& resource) const;

private:
    Json ask_authority(const MeshConfig& config, const std::string& endpoint, Json payload) const;

    MeshClientOptions options_;
};

} // namespace excubitor::federation
