// Domain: cf-tunnel
// What the tunnel broker may change, decided before anything is asked of Cloudflare to be changed (src/cf-tunnel/
// route-service.ts, access-service.ts, access-policy-service.ts, access-token-header-service.ts, removal-service.ts).
// Everything here is a pure function; a refusal is a Rejected.
#pragma once

#include "cf_tunnel/cloudflare.hpp"

#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::cf_tunnel {

/** RouteRejectedError: the request is refused (400), as opposed to a failure of Cloudflare's (502). */
class Rejected : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

using Hostnames = std::vector<std::string>;
bool is_allowed(const std::string& hostname, const Hostnames& allowed);
/** The host name, trimmed and in lower case. Throws Rejected when it is not in the list; `verb` is what cannot be done. */
std::string require_allowed(const std::string& hostname, const Hostnames& allowed, const std::string& verb = "変更できない");

// --- Ingress rules. The last one, without a host name, takes everything else and is never touched. ---

struct NewRoute {
    std::string hostname;
    std::string service;
    std::string path;
    /** cloudflared's originRequest. */
    std::optional<Json> origin;
};
Json add_route(const Json& ingress, const NewRoute& route, const Hostnames& allowed);
Json remove_route(const Json& ingress, const std::string& hostname, const std::string& path, const Hostnames& allowed);
/** [{hostname, path, service, mutable, access_required}] */
Json describe_routes(const Json& ingress, const Hostnames& allowed);

// --- Access applications ---

/** The host name, or it with a literal path behind it. */
std::string app_domain(const std::string& hostname, const std::string& path);
std::optional<AccessApp> find_app(const std::vector<AccessApp>& apps, const std::string& domain);
std::string require_app_name(const std::string& name);
/** The id of an existing Allow policy; none is made here. */
std::string require_allow_policy(const Json& policies, const std::string& id);

struct AccessIdentity {
    std::string team_domain;
    std::string team_name;
    std::string audience;
};
/** Throws std::runtime_error when Cloudflare's values do not look right. */
AccessIdentity access_identity(const std::string& auth_domain, const AccessApp& app);
/** cloudflared checks the JWT before it passes a request on. */
Json access_origin(const AccessIdentity& identity);
Json with_access(const std::optional<Json>& runtime, const AccessIdentity& identity);
/** Unset when nothing is left. */
std::optional<Json> without_access(const std::optional<Json>& runtime);

// --- DNS and tunnels ---

/** "a.b.example.com": b.example.com, example.com */
std::vector<std::string> zone_candidates(const std::string& hostname);
/** Whether the CNAME has to be made; another record in its place is refused. */
bool must_create_cname(const std::vector<DnsRecord>& records, const std::string& target);
/** The record to delete; unset when there is none at all. */
std::optional<std::string> cname_to_delete(const std::vector<DnsRecord>& records, const std::string& target);
/** Only by its name typed in, without routes and without a connected cloudflared. */
void require_deletable(const Tunnel& tunnel, const Json& ingress, const std::string& confirm);

// --- Who gets through ---

/** {id, name, decision, emails, loginMethods, otherRules} */
Json summarize_policy(const Json& policy, const Json& providers);
struct MembersPlan {
    Json include;
    Json require;
    Json exclude;
    Json before;
    /** {emails, loginMethodIds} */
    Json after;
    bool changed = false;
};
/** Exactly these addresses, by exactly these ways to sign in. */
MembersPlan plan_members(const Json& policy, const Json& providers, const std::vector<std::string>& emails, const std::vector<std::string>& login_methods,
                         bool replace_other_rules);

// --- read_service_tokens_from_header ---

/** A header's name, or null to take it off. */
std::optional<std::string> require_token_header(const Json& header);
/** The one self-hosted application of the whole host. */
AccessApp select_token_header_app(const std::vector<AccessApp>& apps, const std::string& hostname);
std::optional<std::string> token_header_of(const Json& app);
/** The application as it is with only the header changed, ready to be put. */
Json with_token_header(const Json& app, const std::optional<std::string>& header);

} // namespace excubitor::cf_tunnel
