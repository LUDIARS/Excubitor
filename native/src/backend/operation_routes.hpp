// Domain: http-api
// Requests to do something here or on another node (src/federation/operations/local-routes.ts,
// peer-operation-routes.ts, public-routes.ts, reauthorize-routes.ts, bundle-routes.ts, src/revisor-build/
// mesh-routes.ts, source-routes.ts):
//   /api/v1/operations[/:id]                   this node's own, from its screen; with `ctx` as a chain
//   /api/v1/peers/:id/operations[/:opId]       sent on to a peer, signed; the first with `ctx` as a chain
//   /api/v1/revisor-builds/:id/:action         a build Revisor on this machine wants done elsewhere
// and, from a peer whose caller is known already (federation/mesh_service):
//   /api/v1/federation/operations[/:id], .../operations/reauthorize, .../operations/revisor-build[/:id]
//   /api/v1/federation/git/bundle              a repository's main branch for a node that cannot reach GitHub
#pragma once

#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "chain/http_chains.hpp"
#include "federation/inbound_auth.hpp"
#include "operations/accept.hpp"
#include "operations/operation_chains.hpp"
#include "operations/peer_operations.hpp"
#include "operations/reauthorize.hpp"
#include "revisor_build/dispatch.hpp"

#include <functional>
#include <optional>
#include <string>
#include <variant>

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
    /** Unset: operation.request is no chain here. */
    chain::HttpChains* chains = nullptr;
    operations::OperationChains* operation_chains = nullptr;
    /** Unset: operation.peer.request is no chain here. */
    operations::PeerOperations* peer_operations = nullptr;
};

/** One request that starts an operation as a chain. */
struct OperationChainStart {
    chain::HttpChains* chains = nullptr;
    operations::OperationChains* operations = nullptr;
    portus::ChainContext context;
    /** What was asked, for telling one request from another; without a value that must not be kept. */
    portus::Json params;
    /** The action that was asked for: an update of a service that is not here becomes a bootstrap. */
    std::string action;
};
/** `prepare` checks the request; it is not asked about a chain that is there already, which answers whatever became of the rest. */
LocalResponse start_operation_chain(const OperationChainStart& start, const std::function<std::variant<operations::Prepared, operations::Rejection>()>& prepare);

void add_operation_routes(ApiRouter& router, const OperationRoutesDeps& deps);

/** The routes for peers; nullopt: not one of them. */
std::optional<LocalResponse> answer_peer_operation(const OperationRoutesDeps& deps, const federation::Caller& caller, const LocalRequest& request);

/** isLocalHttpRequest: from a program on this machine, not passed on by a proxy and not from another site's page. */
bool is_loopback_request(const LocalRequest& request);

} // namespace excubitor::backend
