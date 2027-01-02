// Domain: http-api
// The routes that change what runs (src/index.ts), each one an operation asked of the supervisor:
//   GET  /api/v1/local-control/status
//   POST /api/v1/excubitor/control                  start; stop / restart after this answer went out
//   GET  /api/v1/services/:code/android-status
//   POST /api/v1/services/:code/control             start / stop / restart; with a `ctx`, as a chain (chain/service_lifecycle.hpp)
//   POST /api/v1/services/:code/emergency           kill-port / claude-port-fix
#pragma once

#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "chain/http_chains.hpp"
#include "chain/service_lifecycle.hpp"
#include "db/shared_database.hpp"
#include "local_control/service_adapter.hpp"

namespace excubitor::backend {

struct ControlRoutesDeps {
    const CatalogState* catalog = nullptr;
    const local_control::ServiceAdapter* control = nullptr;
    db::SharedDatabase* database = nullptr;
    /** syncDockerInstances, not waited for. */
    std::function<void()> sync_docker;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
    /** Both or neither: without them a `ctx` is refused. */
    chain::HttpChains* chains = nullptr;
    chain::ServiceLifecycle* lifecycle = nullptr;
};

void add_control_routes(ApiRouter& router, ControlRoutesDeps deps);

} // namespace excubitor::backend
