// Domain: intrusion
// data/intrusion-config.json (src/intrusion/config.ts, origin.ts): the public host names this machine's gateway answers for,
// their origins, and the tunnels that lead here. Without the file nothing is guarded, and that is said so.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace excubitor::intrusion {

using Json = lapilli::Json;

/** Callers known by their provider's addresses that may come from abroad, on these paths. */
struct ForeignSources {
    std::vector<std::string> cidrs;
    std::vector<std::string> paths;
};

struct Adoption {
    std::string tunnel_id;
    std::string source_hash;
};

struct Route {
    std::string hostname;
    /** The Host cloudflared sends instead of the host name; empty without one. */
    std::string route_key;
    /** The tunnel rule's path; empty for the whole host. */
    std::string path;
    /** The Host the origin gets instead; empty: the host name. */
    std::string forward_host;
    std::string service;
    std::string origin;
    /** Paths other countries may reach when one of the headers is there. */
    std::vector<std::string> foreign_paths;
    std::vector<std::string> foreign_headers;
    std::optional<ForeignSources> foreign_sources;
    std::optional<Adoption> adopt;
    /** As it was given; an approval of an existing origin names it by its hash. */
    Json document;

    [[nodiscard]] const std::string& key() const { return route_key.empty() ? hostname : route_key; }
    [[nodiscard]] const std::string& origin_host() const { return forward_host.empty() ? hostname : forward_host; }
};

struct TunnelHosts {
    std::string id;
    std::vector<std::string> hostnames;
};

struct Config {
    std::string site;
    std::vector<std::string> allowed_countries;
    /** request-filter refuses single requests; site-cutoff (also without a value) closes the whole entrance. */
    bool request_filter = false;
    long long requests_per_minute = 600;
    long long auth_failures_per_minute = 20;
    std::vector<Route> routes;
    std::vector<TunnelHosts> tunnels;
};

/** Throws std::runtime_error with the first problem. */
Config parse_config(const Json& document);
/** EXCUBITOR_INTRUSION_CONFIG, else <root>/data/intrusion-config.json; nullopt when the latter is not there. Throws. */
std::optional<Config> read_config(const env::Reader& env, const std::string& root);

/** The port of "http://<private IPv4>:<port>"; nullopt for every other origin. */
std::optional<int> private_http_port(const std::string& origin);
/** "https://<name>.cloudfront.net" */
bool is_cloudfront(const std::string& origin);

} // namespace excubitor::intrusion
