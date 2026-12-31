// Domain: http-api
// The mesh on this node's own screens (src/federation/mesh-routes.ts, peer-routes.ts, src/overview/cache.ts), and
// the routes for peers on 17332, where only a request to this very machine arrives:
//   /api/v1/peers*                     the known nodes and a connection test
//   /api/v1/federation/self            this node's name, listener and how it authenticates; never its token
//   /api/v1/federation/mesh, /services the nodes together
//   /api/v1/federation/coverage*       which services this node looks after
//   /api/v1/overview                   the first screen
#pragma once

#include "backend/api_router.hpp"
#include "federation/mesh_service.hpp"

namespace excubitor::backend {

struct FederationRoutesDeps {
    const env::Reader* env = nullptr;
    federation::MeshService* mesh = nullptr;
    federation::PeerStore* peers = nullptr;
    db::SharedDatabase* database = nullptr;
    const CatalogState* catalog = nullptr;
    std::string node;
    std::function<federation::ListenerStatus()> listener;
    /** Whether the peers and the coverage are changed here; otherwise those routes do not exist. */
    bool may_write = false;
    std::function<std::string()> new_id;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

void add_federation_routes(ApiRouter& router, const FederationRoutesDeps& deps);

} // namespace excubitor::backend
