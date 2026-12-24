// Domain: http-api
// The Cloudflare broker (src/cf-tunnel/router.ts, access-router.ts, access-policy-router.ts,
// access-token-header-router.ts, removal-router.ts): sessions change tunnel routes, DNS and Access applications through these
// routes and never see the token. Only host names in the administrator's list can be changed.
//   GET  /api/v1/cf-tunnel/routes, POST the same, POST /api/v1/cf-tunnel/routes/remove
//   POST /api/v1/cf-tunnel/dns, /dns/remove, /tunnels/remove
//   GET  /api/v1/cf-access/policies, /policies/:id, /identity-providers, PUT /policies/:id/members
//   POST /api/v1/cf-access/apps, /apps/remove; GET and PUT /api/v1/cf-access/apps/token-header
// A refused request is 400, a failure of Cloudflare's 502.
#pragma once

#include "backend/api_router.hpp"
#include "cf_tunnel/cloudflare.hpp"
#include "common/env.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::backend {

struct CfTunnelDeps {
    const env::Reader* env = nullptr;
    /** The Vault's values of these names. */
    std::function<lapilli::Json(const std::vector<std::string>& names)> vault_values;
    /** The host names that may be changed, in lower case. */
    std::function<std::vector<std::string>()> allowed;
    std::function<std::optional<lapilli::Json>(const std::string& service)> runtime_config;
    /** {configured, keys} */
    std::function<lapilli::Json(const std::string& service, const std::optional<lapilli::Json>& value)> save_runtime_config;
    /** Throws when a protected host name would leave the intrusion gateway. */
    std::function<void(const std::string& hostname, const std::string& service)> check_route;
    cf_tunnel::Fetch fetch;
    std::function<void(const std::string& logger, int level, const std::string& message, const lapilli::Json& fields)> log;
};

void add_cf_tunnel_routes(ApiRouter& router, CfTunnelDeps deps);

} // namespace excubitor::backend
