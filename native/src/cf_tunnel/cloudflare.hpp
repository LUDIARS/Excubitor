// Domain: cf-tunnel
// The Cloudflare calls of the tunnel broker (src/cf-tunnel/cloudflare-*.ts): one REST call at a time, its envelope
// {success, errors, result} opened here. The token goes into the header only; no message or log holds it.
#pragma once

#include "common/env.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::cf_tunnel {

using Json = lapilli::Json;
using Fetch = std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>;

struct Credentials {
    std::string token;
    std::string account_id;
};

/** EXCUBITOR_CF_API_TOKEN and EXCUBITOR_CF_ACCOUNT_ID, else the Vault's CF_API_TOKEN and CF_ACCOUNT_ID. Throws when one is missing. */
Credentials resolve_credentials(const env::Reader& env, const std::function<Json(const std::vector<std::string>& names)>& vault_values);

struct Tunnel {
    std::string id;
    std::string name;
    /** healthy, degraded, down, inactive or unknown */
    std::string status;
};

struct AccessApp {
    std::string id;
    std::string name;
    /** A host name, or one with a path. */
    std::string domain;
    /** Goes into a service's runtime config only: never into an answer or a log. */
    std::string audience;
    std::string type;
};

struct DnsRecord {
    std::string id;
    std::string type;
    std::string content;
    bool proxied = false;
};

struct Zone {
    std::string id;
    std::string name;
};

class Cloudflare {
public:
    Cloudflare(Credentials credentials, Fetch fetch) : credentials_(std::move(credentials)), fetch_(std::move(fetch)) {}

    [[nodiscard]] std::vector<Tunnel> tunnels() const;
    /** The remote-managed configuration; {} when there is none. */
    [[nodiscard]] Json tunnel_config(const std::string& tunnel) const;
    /** What Cloudflare has afterwards. */
    [[nodiscard]] Json put_tunnel_config(const std::string& tunnel, const Json& config) const;
    void delete_tunnel(const std::string& tunnel) const;

    [[nodiscard]] std::optional<Zone> zone(const std::string& name) const;
    [[nodiscard]] std::vector<DnsRecord> records(const std::string& zone, const std::string& hostname) const;
    void create_proxied_cname(const std::string& zone, const std::string& hostname, const std::string& target) const;
    void delete_record(const std::string& zone, const std::string& record) const;

    /** [{id, name, decision}] */
    [[nodiscard]] Json policies() const;
    /** {id, name, decision, include, require, exclude} */
    [[nodiscard]] Json policy(const std::string& id) const;
    /** Name and decision stay as `policy` has them. */
    void put_policy_rules(const Json& policy, const Json& include, const Json& require, const Json& exclude) const;
    /** [{id, name, type}]; their configuration (client secrets) is left out. */
    [[nodiscard]] Json identity_providers() const;
    /** <team>.cloudflareaccess.com */
    [[nodiscard]] std::string auth_domain() const;

    [[nodiscard]] std::vector<AccessApp> apps() const;
    [[nodiscard]] AccessApp create_app(const std::string& name, const std::string& domain, const std::string& policy) const;
    /** As Cloudflare has it, the audience included. */
    [[nodiscard]] Json app(const std::string& id) const;
    /** Replaces the whole application. */
    void put_app(const std::string& id, const Json& config) const;
    void delete_app(const std::string& id) const;

private:
    [[nodiscard]] Json call(const std::string& method, const std::string& path, const std::optional<Json>& body = std::nullopt, long long* pages = nullptr) const;
    /** A list of the account's, every page of it. */
    [[nodiscard]] Json listed(const std::string& path) const;
    [[nodiscard]] Json account(const std::string& method, const std::string& path, const std::optional<Json>& body = std::nullopt) const;

    Credentials credentials_;
    Fetch fetch_;
};

} // namespace excubitor::cf_tunnel
