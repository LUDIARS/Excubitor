// Domain: launch
// The launcher (src/launch/router.ts): what starts with this PC, what a service needs before it starts,
// starting and stopping several at once, and the project cards.
//   GET  /api/v1/launch/plan[?tier=saas,infra]   PUT /api/v1/launch/profile
//   POST /api/v1/launch/preflight | start | stop
//   PUT  /api/v1/services/:code/corpus-pref | autostart-pref | catalog-info
//   GET  /api/v1/projects
#pragma once

#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "catalog/fragments.hpp"
#include "chain/http_chains.hpp"
#include "chain/service_launch.hpp"
#include "db/shared_database.hpp"
#include "local_control/service_adapter.hpp"
#include "monitor/downtime.hpp"
#include "supervisor/service_env.hpp"

namespace excubitor::backend {

struct LaunchRoutesDeps {
    const CatalogState* catalog = nullptr;
    const local_control::ServiceAdapter* control = nullptr;
    db::SharedDatabase* database = nullptr;
    monitor::DowntimeReader* downtime = nullptr;
    const supervisor::ServiceEnv* service_env = nullptr;
    /** Where the service-owned catalogs are (catalog-info writes one of them). */
    std::function<catalog::FragmentContext()> fragments;
    /** Reads the catalog again after such a write. */
    std::function<void(const std::string& reason)> reload_catalog;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
    /** The pause between start tiers. */
    std::chrono::milliseconds tier_gap{1500};
    /** Both or neither: without them a `ctx` is not looked at. */
    chain::HttpChains* chains = nullptr;
    chain::ServiceLaunch* launch = nullptr;
};

void add_launch_routes(ApiRouter& router, LaunchRoutesDeps deps);

/** readProjectView without the downtime: the project cards as they are now. */
lapilli::Json project_cards(const CatalogState& catalog, db::SharedDatabase& database);

/** cleanSubdomain: a lower-case hostname label, nullopt when empty. Throws std::runtime_error. */
std::optional<std::string> clean_subdomain(const std::optional<std::string>& input);
/** cleanFrontendUrl: an http(s) URL without fragment and trailing '/', nullopt when empty. Throws. */
std::optional<std::string> clean_frontend_url(const std::optional<std::string>& input);

} // namespace excubitor::backend
