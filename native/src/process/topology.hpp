// Domain: env-management-and-injection
// Topology env (src/process/topology.ts): <CODE>_PORT / <CODE>_URL for every service with a
// port, then each service's `provides` (${port} / ${host} expanded) on top. Hosts default to
// localhost; EXCUBITOR_TOPOLOGY_HOSTS (code=host,...) overrides them per site.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <map>
#include <string>
#include <vector>

namespace excubitor::process {

using Json = lapilli::Json;

/** envKey(code): upper case, every other character '_' (per UTF-16 unit). */
std::string env_key(const std::string& code);

/** parseTopologyHosts(raw). Throws std::invalid_argument with Node's message. */
std::map<std::string, std::string> parse_topology_hosts(const std::string& raw);

/** buildTopologyEnv(catalog, hosts). */
Json build_topology_env(const Json& catalog, const std::map<std::string, std::string>& hosts);

/** setTopologyFromCatalog: an invalid override is ignored (`warnings` gets the reason). */
Json topology_from_catalog(const Json& catalog, const env::Reader& env, std::vector<std::string>& warnings);

} // namespace excubitor::process
