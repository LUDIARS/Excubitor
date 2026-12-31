// Domain: mcp-server
// The `remote_mcp:` section of excubitor.config.yaml and the environment of the remote MCP server (src/remote-mcp/config.ts).
// Anything missing or malformed stops the start.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::remote_mcp {

using lapilli::Json;

/** The key of allowed_services for every service without an entry of its own. */
inline constexpr const char* kAnyService = "*";

struct RateLimits {
    int read = 60;
    int control = 10;
    int spawn = 3;
    int oauth = 30;
};

/** Who may open the consent page (spec §17). */
enum class IdentitySource {
    /** The Cf-Access-Jwt-Assertion of a Cloudflare Access application (the Tunnel entrance). */
    access,
    /** An OIDC login at Cernere (the CloudFront entrance). */
    cernere,
};

/** remote_mcp.cernere: this server as an OIDC client of the C++ Cernere. */
struct CernereSettings {
    /** Cernere's CERNERE_OIDC_ISSUER: "https://<public name>", where the browser logs in. */
    std::string issuer;
    std::string client_id;
    /** Cernere user ids (the id_token's sub) that may log in. */
    std::vector<std::string> allowed_subjects;
    /** Where this server itself reaches the same Cernere (loopback http), instead of the public name. */
    std::optional<std::string> backchannel_url;
    /** EXCUBITOR_REMOTE_MCP_CERNERE_CLIENT_SECRET (Vault). */
    std::string client_secret;
};

struct Config {
    /** "https://mcp.example.com" */
    std::string public_base_url;
    std::string client_id;
    std::vector<std::string> redirect_uris;
    std::vector<std::string> allowed_emails;
    IdentitySource identity = IdentitySource::access;
    CernereSettings cernere;
    std::string access_team_domain;
    std::string access_audience;
    int access_token_ttl_sec = 600;
    int refresh_token_ttl_sec = 30 * 86400;
    /** How long a start or restart is waited for. The answer comes in one piece, so the entrance in front must wait longer (CloudFront: 60 s at most without a quota raise). */
    int control_timeout_sec = 200;
    std::string db_path = "data/remote-mcp.sqlite";
    /** service code or "*" -> start / stop / restart */
    std::map<std::string, std::vector<std::string>> allowed_services;
    std::vector<std::string> spawn_templates;
    std::vector<std::string> spawn_projects;
    RateLimits rate_limits;

    std::string client_secret;
    std::string excubitor_url;
    /** Only with spawn templates. */
    std::optional<std::string> concordia_url;
    std::optional<std::string> concordia_caller_token;
    int listen_port = 0;

    /** The resource the tokens are for: "<public_base_url>/mcp". */
    [[nodiscard]] std::string resource() const { return public_base_url + "/mcp"; }
};

/** parseRemoteMcpSection: the section alone. `raw` is null when it is not declared. Throws std::runtime_error. */
Config parse_section(const Json& raw, const env::Reader& env);

/** loadRemoteMcpConfig: the section with what the environment adds. Throws std::runtime_error. */
Config load_config(const Json& raw, const env::Reader& env);

/** The database alone, for the command line. */
std::string db_path_of(const Json& raw);

} // namespace excubitor::remote_mcp
