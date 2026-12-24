// Domain: intrusion
// The rules of the tunnels that lead to the gateway (src/intrusion/route-plan.ts, containment.ts, coverage.ts): which rule belongs
// to which route, closing them all, and checking that nothing gets past the gateway.
#pragma once

#include "intrusion/config.hpp"

#include <functional>
#include <string>
#include <vector>

namespace excubitor::intrusion {

/** The two calls to Cloudflare that are needed here. */
struct TunnelControl {
    std::function<Json(const std::string& tunnel)> read;
    std::function<void(const std::string& tunnel, const Json& config)> write;
};

/** Host name and path are the route's. */
bool is_rule_of(const Json& rule, const Route& route);
/** A rule's (or the whole configuration's) originRequest; {} without one. Throws when it is no object. */
Json origin_options(const Json& rule);
/** rule[key] of the rule's own options, else of the general ones; null when neither has it. */
Json origin_option(const Json& own, const Json& general, const char* key);

/** The ingress with every named host answered by Cloudflare with 503. Throws when a host or the last rule is missing. */
Json blocked_ingress(const Json& ingress, const std::vector<std::string>& hosts);
/**
 * Closes the tunnels one after another and reads each again to be sure; `keep` gets how a tunnel was before it is changed. Throws
 * when any of them is not known to be closed, after trying them all.
 */
void contain_tunnels(const TunnelControl& api, const Config& config, const std::vector<std::string>& allowed,
                     const std::function<void(const std::string& tunnel, const Json& before)>& keep);

/** {state, gaps}: read only. */
Json verify_coverage(const TunnelControl& api, const Config& config, int gateway_port);

/** The configuration with the tunnel's routes led to the gateway. Throws when a rule is not as the settings say. */
Json plan_gateway_routes(const Json& before, const std::vector<Route>& routes, const TunnelHosts& tunnel, int port);

} // namespace excubitor::intrusion
