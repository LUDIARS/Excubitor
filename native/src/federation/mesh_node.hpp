// Domain: federation
// The known peers and this node’s authenticated monitoring requests.
#pragma once

#include "federation/mesh_client.hpp"

#include <functional>
#include <string>

namespace excubitor::federation {

class MeshNode {
public:
    using Fetch = std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>;

    /** `database` has the schema already. */
    MeshNode(const env::Reader& env, db::SharedDatabase& database, Fetch fetch = lapilli::http::fetch);

    PeerStore& peers() { return peers_; }
    const MeshClient& client() const { return client_; }

    std::string mesh_token() const;
    std::vector<RemotePeer> monitoring_peers();

private:
    const env::Reader& env_;
    PeerStore peers_;
    MeshClient client_;
};

} // namespace excubitor::federation
