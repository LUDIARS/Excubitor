// Domain: cf-tunnel
#include "cf_tunnel/cloudflare.hpp"

#include "common/json_fields.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <regex>
#include <stdexcept>

namespace excubitor::cf_tunnel {
namespace {

using fields::text;
using fields::text_or_empty;

std::string segment(const std::string& id) { return "/" + lapilli::url::encode_uri_component(id); }

AccessApp app_of(const Json& item, const std::string& name, const std::string& domain, const std::string& type) {
    return {text_or_empty(item, "id"), text(item, "name").value_or(name), text(item, "domain").value_or(domain), text_or_empty(item, "aud"),
            text(item, "type").value_or(type)};
}

/** The list, or [] when it is missing. */
Json rules(const Json& policy, const char* key) { return fields::list(policy, key); }

} // namespace

Credentials resolve_credentials(const env::Reader& env, const std::function<Json(const std::vector<std::string>& names)>& vault_values) {
    const auto from_env = [&env](const char* name) { return lapilli::text::js_trim(env.get(name).value_or("")); };
    Credentials credentials{from_env("EXCUBITOR_CF_API_TOKEN"), from_env("EXCUBITOR_CF_ACCOUNT_ID")};
    if (credentials.token.empty() || credentials.account_id.empty()) {
        const Json stored = vault_values({"CF_API_TOKEN", "CF_ACCOUNT_ID"});
        if (credentials.token.empty()) credentials.token = lapilli::text::js_trim(text_or_empty(stored, "CF_API_TOKEN"));
        if (credentials.account_id.empty()) credentials.account_id = lapilli::text::js_trim(text_or_empty(stored, "CF_ACCOUNT_ID"));
    }
    std::string missing;
    if (credentials.token.empty()) missing = "CF_API_TOKEN (または EXCUBITOR_CF_API_TOKEN)";
    if (credentials.account_id.empty()) missing += std::string(missing.empty() ? "" : " / ") + "CF_ACCOUNT_ID (または EXCUBITOR_CF_ACCOUNT_ID)";
    if (!missing.empty()) throw std::runtime_error("Cloudflare API 資格情報が未設定: Excubitor の Vault (WebUI「環境変数」) に " + missing + " を登録する");
    return credentials;
}

Json Cloudflare::call(const std::string& method, const std::string& path, const std::optional<Json>& body, long long* pages) const {
    lapilli::http::ClientRequest request;
    request.method = method;
    request.url = "https://api.cloudflare.com/client/v4" + path;
    request.headers = {{"Authorization", "Bearer " + credentials_.token}, {"content-type", "application/json"}};
    if (body) request.body = lapilli::json::stringify(*body);
    const auto response = fetch_(request);

    // Not the account's number, nor any other.
    static const std::regex kId("[0-9a-fA-F]{32}");
    const std::string label = "Cloudflare API " + method + " " + std::regex_replace(path, kId, "<id>") + " → ";
    const std::string status = std::to_string(response.status);
    const auto envelope = lapilli::json::try_parse(response.body);
    if (!envelope) throw std::runtime_error(label + "HTTP " + status + " (非 JSON 応答)");
    if (response.ok() && fields::is_true(*envelope, "success")) {
        const Json* info = fields::member(*envelope, "result_info");
        if (pages != nullptr) *pages = info == nullptr ? 1 : static_cast<long long>(fields::number(*info, "total_pages").value_or(1));
        const Json* result = fields::member(*envelope, "result");
        return result == nullptr ? Json(nullptr) : *result;
    }
    std::string detail;
    for (const Json& error : fields::list(*envelope, "errors")) {
        const auto code = fields::number(error, "code");
        detail += (detail.empty() ? "" : "; ") + (code ? lapilli::json::number_to_js_string(*code) : "?") + ": " + text(error, "message").value_or("unknown");
    }
    throw std::runtime_error(label + status + " " + (detail.empty() ? "(詳細なし)" : detail));
}

Json Cloudflare::account(const std::string& method, const std::string& path, const std::optional<Json>& body) const {
    return call(method, "/accounts/" + credentials_.account_id + path, body);
}

Json Cloudflare::listed(const std::string& path) const {
    // More than any account has; an answer that keeps promising pages ends here.
    constexpr long long kMostPages = 100;
    const std::string start = "/accounts/" + credentials_.account_id + path;
    long long pages = 1;
    Json items = call("GET", start, std::nullopt, &pages);
    for (long long page = 2; page <= std::min(pages, kMostPages) && items.is_array(); ++page) {
        const Json more = call("GET", start + (path.find('?') == std::string::npos ? "?" : "&") + "page=" + std::to_string(page));
        if (!more.is_array() || more.empty()) break;
        for (const Json& item : more) items.push_back(item);
    }
    return items;
}

std::vector<Tunnel> Cloudflare::tunnels() const {
    std::vector<Tunnel> out;
    for (const Json& item : listed("/cfd_tunnel?is_deleted=false")) {
        out.push_back({text_or_empty(item, "id"), text_or_empty(item, "name"), text(item, "status").value_or("unknown")});
    }
    return out;
}

namespace {
Json config_of(const Json& result) {
    const Json* config = fields::member(result, "config");
    return config != nullptr && config->is_object() ? *config : Json::object();
}
} // namespace

Json Cloudflare::tunnel_config(const std::string& tunnel) const { return config_of(account("GET", "/cfd_tunnel" + segment(tunnel) + "/configurations")); }

Json Cloudflare::put_tunnel_config(const std::string& tunnel, const Json& config) const {
    Json body = Json::object();
    body["config"] = config;
    return config_of(account("PUT", "/cfd_tunnel" + segment(tunnel) + "/configurations", body));
}

void Cloudflare::delete_tunnel(const std::string& tunnel) const { (void)account("DELETE", "/cfd_tunnel" + segment(tunnel)); }

std::optional<Zone> Cloudflare::zone(const std::string& name) const {
    const std::string query = lapilli::url::serialize_query({{"name", name}, {"account.id", credentials_.account_id}});
    for (const Json& item : call("GET", "/zones?" + query)) {
        if (lapilli::text::ascii_iequals(text_or_empty(item, "name"), name)) return Zone{text_or_empty(item, "id"), text_or_empty(item, "name")};
    }
    return std::nullopt;
}

std::vector<DnsRecord> Cloudflare::records(const std::string& zone, const std::string& hostname) const {
    std::vector<DnsRecord> out;
    for (const Json& item : call("GET", "/zones" + segment(zone) + "/dns_records?" + lapilli::url::serialize_query({{"name", hostname}}))) {
        out.push_back({text_or_empty(item, "id"), text_or_empty(item, "type"), text_or_empty(item, "content"), fields::is_true(item, "proxied")});
    }
    return out;
}

void Cloudflare::create_proxied_cname(const std::string& zone, const std::string& hostname, const std::string& target) const {
    (void)call("POST", "/zones" + segment(zone) + "/dns_records",
               Json{{"type", "CNAME"}, {"name", hostname}, {"content", target}, {"proxied", true}, {"comment", "Excubitor cf-tunnel broker"}});
}

void Cloudflare::delete_record(const std::string& zone, const std::string& record) const {
    (void)call("DELETE", "/zones" + segment(zone) + "/dns_records" + segment(record));
}

Json Cloudflare::policies() const {
    Json out = Json::array();
    for (const Json& item : listed("/access/policies")) {
        out.push_back(Json{{"id", text_or_empty(item, "id")}, {"name", text_or_empty(item, "name")}, {"decision", text(item, "decision").value_or("unknown")}});
    }
    return out;
}

Json Cloudflare::policy(const std::string& id) const {
    const Json item = account("GET", "/access/policies" + segment(id));
    Json out = Json::object();
    out["id"] = text_or_empty(item, "id");
    out["name"] = text_or_empty(item, "name");
    out["decision"] = text(item, "decision").value_or("unknown");
    for (const char* key : {"include", "require", "exclude"}) out[key] = rules(item, key);
    return out;
}

void Cloudflare::put_policy_rules(const Json& policy, const Json& include, const Json& require, const Json& exclude) const {
    Json body = Json::object();
    body["name"] = policy.at("name");
    body["decision"] = policy.at("decision");
    body["include"] = include;
    body["require"] = require;
    body["exclude"] = exclude;
    (void)account("PUT", "/access/policies" + segment(policy.at("id").get<std::string>()), body);
}

Json Cloudflare::identity_providers() const {
    Json out = Json::array();
    for (const Json& item : listed("/access/identity_providers")) {
        out.push_back(Json{{"id", text_or_empty(item, "id")}, {"name", text_or_empty(item, "name")}, {"type", text(item, "type").value_or("unknown")}});
    }
    return out;
}

std::string Cloudflare::auth_domain() const { return lapilli::text::ascii_lower(text_or_empty(account("GET", "/access/organizations"), "auth_domain")); }

std::vector<AccessApp> Cloudflare::apps() const {
    std::vector<AccessApp> out;
    for (const Json& item : listed("/access/apps")) out.push_back(app_of(item, "", "", "unknown"));
    return out;
}

AccessApp Cloudflare::create_app(const std::string& name, const std::string& domain, const std::string& policy) const {
    Json body = Json{{"name", name}, {"domain", domain}, {"type", "self_hosted"}, {"session_duration", "24h"}, {"app_launcher_visible", true}};
    body["policies"] = Json::array();
    body["policies"].push_back(Json{{"id", policy}, {"precedence", 1}});
    return app_of(account("POST", "/access/apps", body), name, domain, "self_hosted");
}

Json Cloudflare::app(const std::string& id) const { return account("GET", "/access/apps" + segment(id)); }

void Cloudflare::put_app(const std::string& id, const Json& config) const { (void)account("PUT", "/access/apps" + segment(id), config); }

void Cloudflare::delete_app(const std::string& id) const { (void)account("DELETE", "/access/apps" + segment(id)); }

} // namespace excubitor::cf_tunnel
