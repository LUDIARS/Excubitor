// Domain: http-api
// Requests to do something here or on another node (src/federation/operations/local-routes.ts,
// peer-operation-routes.ts, public-routes.ts, reauthorize-routes.ts, bundle-routes.ts, src/revisor-build/
// mesh-routes.ts, source-routes.ts):
//   /api/v1/operations[/:id]                   this node's own, from its screen
//   /api/v1/peers/:id/operations[/:opId]       sent on to a peer, signed
//   /api/v1/revisor-builds/:id/:action         a build Revisor on this machine wants done elsewhere
// and, from a peer whose caller is known already (federation/mesh_service):
//   /api/v1/federation/operations[/:id], .../operations/reauthorize, .../operations/revisor-build[/:id]
//   /api/v1/federation/git/bundle              a repository's main branch for a node that cannot reach GitHub
#pragma once

#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "federation/inbound_auth.hpp"
#include "operations/accept.hpp"
#include "operations/reauthorize.hpp"
#include "revisor_build/dispatch.hpp"

#include <optional>
#include <string>

namespace excubitor::backend {

struct OperationRoutesDeps {
    const env::Reader* env = nullptr;
    const CatalogState* catalog = nullptr;
    operations::OperationStore* store = nullptr;
    operations::AcceptDeps accept;
    operations::ReauthorizeDeps reauthorize;
    operations::Approvals* approvals = nullptr;
    revisor_build::DispatchDeps builds;
    process::ExecCapture exec;
    std::function<long long()> now_ms;
    /** This machine can build for macOS (tests say so on others). */
    bool is_mac = false;
    std::string arch;
};

void add_operation_routes(ApiRouter& router, const OperationRoutesDeps& deps);

/** The routes for peers; nullopt: not one of them. */
std::optional<LocalResponse> answer_peer_operation(const OperationRoutesDeps& deps, const federation::Caller& caller, const LocalRequest& request);

/** isLocalHttpRequest: from a program on this machine, not passed on by a proxy and not from another site's page. */
bool is_loopback_request(const LocalRequest& request);

} // namespace excubitor::backend
