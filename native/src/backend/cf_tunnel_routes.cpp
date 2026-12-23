#include "backend/cf_tunnel_routes.hpp"

#include "cf_tunnel/plans.hpp"
#include "common/json_fields.hpp"

#include <lapilli/text.hpp>

#include <memory>
#include <stdexcept>

namespace excubitor::backend {
namespace {

using namespace cf_tunnel;
using lapilli::text::ascii_lower;
using lapilli::text::js_trim;

/** The body does not have what the route needs. */
class BadRequest : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

class Broker {
public:
    explicit Broker(CfTunnelDeps deps) : deps_(std::move(deps)) {}

    Json list_routes(const ApiRequest& request) const;
    Json add_route(const ApiRequest& request) const;
    Json remove_route(const ApiRequest& request) const;
    Json ensure_dns(const ApiRequest& request) const;
    Json remove_dns(const ApiRequest& request) const;
    Json remove_tunnel(const ApiRequest& request) const;

    Json list_policies(const ApiRequest&) const { return wrap("policies", cloudflare().policies()); }
    Json list_providers(const ApiRequest&) const { return wrap("identity_providers", cloudflare().identity_providers()); }
    Json read_policy(const ApiRequest& request) const;
    Json replace_members(const ApiRequest& request) const;
    Json ensure_app(const ApiRequest& request) const;
    Json remove_app(const ApiRequest& request) const;
    Json read_token_header(const ApiRequest& request) const;
    Json change_token_header(const ApiRequest& request) const;

    void log(int level, const std::string& message, const Json& fields) const { deps_.log("excubitor.cf-tunnel", level, message, fields); }

private:
    static Json wrap(const char* key, Json value) {
        Json out = Json::object();
        out[key] = std::move(value);
        return out;
    }
    /** From the environment, else from the Vault. Throws when either value is missing. */
    [[nodiscard]] Cloudflare cloudflare() const;
    /** By id or name; without one the only one there is. */
    [[nodiscard]] static Tunnel find_tunnel(const Cloudflare& api, const std::string& wanted);
    [[nodiscard]] static Zone find_zone(const Cloudflare& api, const std::string& hostname);

    CfTunnelDeps deps_;
};

/** A filled text of the body. */
std::string required(const Json& body, const char* key, const std::string& message) {
    const std::string text = fields::text_or_empty(body, key);
    if (text.empty()) throw BadRequest(message);
    return text;
}

/** "" when it is missing or null. */
std::string optional_text(const Json& body, const char* key) {
    const Json* value = fields::member(body, key);
    if (value == nullptr) return "";
    if (!value->is_string()) throw BadRequest(std::string(key) + " は文字列");
    return value->get<std::string>();
}

std::vector<std::string> required_texts(const Json& body, const char* key, bool optional) {
    const Json* value = fields::member(body, key);
    if (value == nullptr && optional) return {};
    std::vector<std::string> out;
    const auto wrong = [key] { return Rejected(std::string(key) + " は文字列の配列"); };
    if (value == nullptr || !value->is_array()) throw wrong();
    for (const Json& item : *value) {
        if (!item.is_string()) throw wrong();
        out.push_back(item.get<std::string>());
    }
    return out;
}

Json tunnel_json(const Tunnel& tunnel) { return Json{{"id", tunnel.id}, {"name", tunnel.name}}; }
Json app_json(const AccessApp& app) { return Json{{"id", app.id}, {"name", app.name}, {"domain", app.domain}}; }
std::string cname_target(const Tunnel& tunnel) { return tunnel.id + ".cfargotunnel.com"; }
Json ingress_of(const Json& config) { return fields::list(config, "ingress"); }
Json or_null(const std::string& text) { return text.empty() ? Json(nullptr) : Json(text); }

Cloudflare Broker::cloudflare() const {
    const auto from_env = [this](const char* name) { return js_trim(deps_.env->get(name).value_or("")); };
    Credentials credentials{from_env("EXCUBITOR_CF_API_TOKEN"), from_env("EXCUBITOR_CF_ACCOUNT_ID")};
    if (credentials.token.empty() || credentials.account_id.empty()) {
        const Json stored = deps_.vault_values({"CF_API_TOKEN", "CF_ACCOUNT_ID"});
        if (credentials.token.empty()) credentials.token = js_trim(fields::text_or_empty(stored, "CF_API_TOKEN"));
        if (credentials.account_id.empty()) credentials.account_id = js_trim(fields::text_or_empty(stored, "CF_ACCOUNT_ID"));
    }
    std::string missing;
    if (credentials.token.empty()) missing = "CF_API_TOKEN (または EXCUBITOR_CF_API_TOKEN)";
    if (credentials.account_id.empty()) missing += std::string(missing.empty() ? "" : " / ") + "CF_ACCOUNT_ID (または EXCUBITOR_CF_ACCOUNT_ID)";
    if (!missing.empty()) throw std::runtime_error("Cloudflare API 資格情報が未設定: Excubitor の Vault (WebUI「環境変数」) に " + missing + " を登録する");
    return {std::move(credentials), deps_.fetch};
}

Tunnel Broker::find_tunnel(const Cloudflare& api, const std::string& wanted) {
    const auto tunnels = api.tunnels();
    const std::string count = std::to_string(tunnels.size()) + " 件";
    if (wanted.empty()) {
        if (tunnels.size() == 1) return tunnels[0];
        throw std::runtime_error("tunnel を指定してください (tunnel=<id|name>)。アカウント内の tunnel は " + count);
    }
    for (const auto& tunnel : tunnels) {
        if (tunnel.id == wanted || tunnel.name == wanted) return tunnel;
    }
    // The other tunnels are not named: whoever asks may only know the listed host names.
    throw std::runtime_error("tunnel \"" + wanted + "\" が見つからない (アカウント内 " + count + "と不一致)");
}

Zone Broker::find_zone(const Cloudflare& api, const std::string& hostname) {
    for (const auto& name : zone_candidates(hostname)) {
        if (auto zone = api.zone(name)) return *zone;
    }
    throw Rejected("\"" + hostname + "\" を含む zone がアカウントに無い");
}

Json Broker::list_routes(const ApiRequest& request) const {
    const auto api = cloudflare();
    const Tunnel tunnel = find_tunnel(api, request.query_value("tunnel").value_or(""));
    const Json config = api.tunnel_config(tunnel.id);
    const auto allowed = deps_.allowed();
    Json out = Json::object();
    out["tunnel"] = tunnel_json(tunnel);
    out["allowed_hostnames"] = allowed;
    out["routes"] = describe_routes(ingress_of(config), allowed);
    return out;
}

Json Broker::add_route(const ApiRequest& request) const {
    const Json body = request.json_or_null();
    const char* needed = "hostname と service は必須";
    NewRoute route{required(body, "hostname", needed), required(body, "service", needed), optional_text(body, "path"), std::nullopt};
    const std::string wanted = optional_text(body, "tunnel");
    deps_.check_route(route.hostname, route.service);
    const auto api = cloudflare();
    const Tunnel tunnel = find_tunnel(api, wanted);
    Json config = api.tunnel_config(tunnel.id);
    const auto allowed = deps_.allowed();
    if (fields::is_true(body, "require_access")) {
        const auto app = find_app(api.apps(), route.hostname);
        if (!app) throw Rejected("hostname \"" + route.hostname + "\" の Access アプリが無い。先に POST /api/v1/cf-access/apps で作る");
        route.origin = access_origin(access_identity(api.auth_domain(), *app));
    }
    const Json ingress = cf_tunnel::add_route(ingress_of(config), route, allowed);
    config["ingress"] = ingress;
    const Json updated = api.put_tunnel_config(tunnel.id, config);
    log(30, "cf-tunnel route added",
        Json{{"tunnel", tunnel.name}, {"hostname", route.hostname}, {"path", or_null(route.path)}, {"requireAccess", route.origin.has_value()}});
    Json out = Json::object();
    out["ok"] = true;
    out["tunnel"] = tunnel_json(tunnel);
    out["require_access"] = route.origin.has_value();
    out["routes"] = describe_routes(updated.contains("ingress") ? ingress_of(updated) : ingress, allowed);
    return out;
}

Json Broker::remove_route(const ApiRequest& request) const {
    const Json body = request.json_or_null();
    const std::string hostname = required(body, "hostname", "hostname は必須");
    const std::string path = optional_text(body, "path");
    const std::string wanted = optional_text(body, "tunnel");
    const auto api = cloudflare();
    const Tunnel tunnel = find_tunnel(api, wanted);
    Json config = api.tunnel_config(tunnel.id);
    const auto allowed = deps_.allowed();
    const Json ingress = cf_tunnel::remove_route(ingress_of(config), hostname, path, allowed);
    config["ingress"] = ingress;
    const Json updated = api.put_tunnel_config(tunnel.id, config);
    log(30, "cf-tunnel route removed", Json{{"tunnel", tunnel.name}, {"hostname", hostname}, {"path", or_null(path)}});
    Json out = Json::object();
    out["ok"] = true;
    out["tunnel"] = tunnel_json(tunnel);
    out["routes"] = describe_routes(updated.contains("ingress") ? ingress_of(updated) : ingress, allowed);
    return out;
}

Json Broker::ensure_dns(const ApiRequest& request) const {
    const Json body = request.json_or_null();
    const std::string given = ascii_lower(js_trim(required(body, "hostname", "hostname は必須")));
    const std::string wanted = optional_text(body, "tunnel");
    const std::string hostname = require_allowed(given, deps_.allowed());
    const auto api = cloudflare();
    const Tunnel tunnel = find_tunnel(api, wanted);
    bool routed = false;
    for (const Json& rule : ingress_of(api.tunnel_config(tunnel.id))) routed = routed || ascii_lower(fields::text_or_empty(rule, "hostname")) == hostname;
    if (!routed) throw Rejected("tunnel に \"" + hostname + "\" の route が無い。先に POST /api/v1/cf-tunnel/routes で足す");
    const Zone zone = find_zone(api, hostname);
    const bool create = must_create_cname(api.records(zone.id, hostname), cname_target(tunnel));
    if (create) api.create_proxied_cname(zone.id, hostname, cname_target(tunnel));
    log(30, "cf-tunnel dns ensured", Json{{"hostname", hostname}, {"zone", zone.name}, {"created", create}});
    return Json{{"ok", true}, {"hostname", hostname}, {"zone", zone.name}, {"created", create}};
}

Json Broker::remove_dns(const ApiRequest& request) const {
    const Json body = request.json_or_null();
    const std::string given = ascii_lower(js_trim(required(body, "hostname", "hostname は必須")));
    const std::string wanted = optional_text(body, "tunnel");
    const std::string hostname = require_allowed(given, deps_.allowed());
    const auto api = cloudflare();
    const Tunnel tunnel = find_tunnel(api, wanted);
    const Zone zone = find_zone(api, hostname);
    const auto record = cname_to_delete(api.records(zone.id, hostname), cname_target(tunnel));
    if (record) api.delete_record(zone.id, *record);
    log(30, "cf-tunnel dns removed", Json{{"hostname", hostname}, {"zone", zone.name}, {"removed", record.has_value()}});
    return Json{{"ok", true}, {"hostname", hostname}, {"zone", zone.name}, {"removed", record.has_value()}};
}

Json Broker::remove_tunnel(const ApiRequest& request) const {
    const Json body = request.json_or_null();
    // "The only one there is" does not count for a deletion.
    const std::string wanted = required(body, "tunnel", "tunnel (id か name) と confirm は必須");
    const std::string confirm = optional_text(body, "confirm");
    const auto api = cloudflare();
    const Tunnel tunnel = find_tunnel(api, wanted);
    require_deletable(tunnel, ingress_of(api.tunnel_config(tunnel.id)), confirm);
    api.delete_tunnel(tunnel.id);
    log(30, "cf-tunnel tunnel removed", Json{{"tunnel", tunnel.name}});
    return Json{{"ok", true}, {"removed", true}, {"tunnel", tunnel_json(tunnel)}};
}

Json Broker::read_policy(const ApiRequest& request) const {
    const auto api = cloudflare();
    const Json policy = api.policy(request.param("id"));
    return wrap("policy", summarize_policy(policy, api.identity_providers()));
}

Json Broker::replace_members(const ApiRequest& request) const {
    const Json body = request.json_or_null();
    if (body.is_null()) throw BadRequest("JSON body が必要");
    const auto emails = required_texts(body, "emails", false);
    const auto methods = required_texts(body, "login_method_ids", true);
    const auto api = cloudflare();
    const Json policy = api.policy(request.param("id"));
    const Json providers = api.identity_providers();
    const MembersPlan plan = plan_members(policy, providers, emails, methods, fields::is_true(body, "replace_other_rules"));
    const bool apply = fields::is_true(body, "apply") && plan.changed;
    Json after = plan.after;
    if (apply) {
        api.put_policy_rules(policy, plan.include, plan.require, plan.exclude);
        after = summarize_policy(api.policy(policy.at("id").get<std::string>()), providers);
        // Addresses are people: only how many goes into the log.
        log(30, "cf-access policy members replaced", Json{{"policyId", policy.at("id")}, {"emails", plan.include.size()}, {"loginMethods", plan.require.size()}});
    }
    return Json{{"ok", true}, {"applied", apply}, {"changed", plan.changed}, {"before", plan.before}, {"after", after}};
}

Json Broker::ensure_app(const ApiRequest& request) const {
    const Json body = request.json_or_null();
    const char* needed = "hostname / name / policy_id / service は必須";
    const std::string given = ascii_lower(js_trim(required(body, "hostname", needed)));
    const std::string given_name = required(body, "name", needed);
    const std::string policy = required(body, "policy_id", needed);
    const std::string service = required(body, "service", needed);
    const std::string domain = app_domain(require_allowed(given, deps_.allowed()), optional_text(body, "path"));
    const std::string name = require_app_name(given_name);
    const auto api = cloudflare();
    auto app = find_app(api.apps(), domain);
    const bool created = !app;
    if (created) app = api.create_app(name, domain, require_allow_policy(api.policies(), policy));
    const AccessIdentity identity = access_identity(api.auth_domain(), *app);
    const Json runtime = deps_.save_runtime_config(service, with_access(deps_.runtime_config(service), identity));
    log(30, "cf-access app ready and runtime-config written", Json{{"domain", domain}, {"service", service}, {"created", created}});
    Json answer = app_json(*app);
    answer["created"] = created;
    return Json{{"ok", true}, {"app", answer}, {"team_domain", identity.team_domain}, {"service", service}, {"runtime_config", runtime}};
}

Json Broker::remove_app(const ApiRequest& request) const {
    const Json body = request.json_or_null();
    const std::string given = ascii_lower(js_trim(required(body, "hostname", "hostname は必須")));
    const std::string service = optional_text(body, "service");
    const std::string domain = app_domain(require_allowed(given, deps_.allowed()), optional_text(body, "path"));
    const auto api = cloudflare();
    const auto app = find_app(api.apps(), domain);
    if (!app) throw Rejected("\"" + domain + "\" と domain が一致する Access アプリが無い");
    api.delete_app(app->id);
    const Json runtime = service.empty() ? Json(nullptr) : deps_.save_runtime_config(service, without_access(deps_.runtime_config(service)));
    log(30, "cf-access app removed", Json{{"domain", domain}, {"service", or_null(service)}, {"appId", app->id}});
    return Json{{"ok", true}, {"removed", app_json(*app)}, {"runtime_config", runtime}};
}

Json Broker::read_token_header(const ApiRequest& request) const {
    const std::string hostname = request.query_value("hostname").value_or("");
    if (hostname.empty()) throw BadRequest("hostname は必須");
    const auto api = cloudflare();
    const std::string host = require_allowed(ascii_lower(js_trim(hostname)), deps_.allowed(), "扱えない");
    const AccessApp app = select_token_header_app(api.apps(), host);
    Json out = wrap("app", app_json(app));
    out["read_service_tokens_from_header"] = fields::or_null(token_header_of(api.app(app.id)));
    return out;
}

Json Broker::change_token_header(const ApiRequest& request) const {
    const Json body = request.json_or_null();
    if (!fields::text(body, "hostname") || !body.contains("header")) throw BadRequest("hostname と header (ヘッダ名か null) は必須");
    const auto api = cloudflare();
    const auto header = require_token_header(body["header"]);
    const std::string host = require_allowed(ascii_lower(js_trim(fields::text_or_empty(body, "hostname"))), deps_.allowed(), "扱えない");
    const AccessApp app = select_token_header_app(api.apps(), host);
    const Json current = api.app(app.id);
    const auto before = token_header_of(current);
    const bool changed = before != header;
    const bool apply = fields::is_true(body, "apply");
    if (apply && changed) {
        api.put_app(app.id, with_token_header(current, header));
        if (token_header_of(api.app(app.id)) != header) {
            throw std::runtime_error("更新後に読み直した read_service_tokens_from_header が要求と一致しない (戻すときは header=" +
                                     lapilli::json::stringify(fields::or_null(before)) + ")");
        }
        log(30, "cf-access token header updated",
            Json{{"hostname", app.domain}, {"appId", app.id}, {"before", fields::or_null(before)}, {"after", fields::or_null(header)}});
    }
    return Json{{"ok", true},      {"plan", !apply},       {"applied", apply && changed}, {"app", app_json(app)}, {"before", fields::or_null(before)},
                {"after", fields::or_null(header)}, {"changed", changed}};
}

} // namespace

void add_cf_tunnel_routes(ApiRouter& router, CfTunnelDeps deps) {
    const auto broker = std::make_shared<const Broker>(std::move(deps));
    const auto add = [&router, &broker](const char* method, const char* path, const char* code, Json (Broker::*work)(const ApiRequest&) const) {
        router.add(method, path, [broker, code, work](const ApiRequest& request) {
            const auto refuse = [&](int status, const char* error, const std::string& message) {
                return json_response(Json{{"error", error}, {"message", message}}, status);
            };
            try {
                return json_response((*broker.*work)(request));
            } catch (const BadRequest& error) {
                return refuse(400, "bad_request", error.what());
            } catch (const std::exception& error) {
                broker->log(40, std::string("cf request failed: ") + code, Json{{"err", error.what()}});
                return refuse(dynamic_cast<const Rejected*>(&error) != nullptr ? 400 : 502, code, error.what());
            }
        });
    };
    add("GET", "/api/v1/cf-tunnel/routes", "cf_tunnel_list_failed", &Broker::list_routes);
    add("POST", "/api/v1/cf-tunnel/routes", "cf_tunnel_add_failed", &Broker::add_route);
    add("POST", "/api/v1/cf-tunnel/routes/remove", "cf_tunnel_remove_failed", &Broker::remove_route);
    add("POST", "/api/v1/cf-tunnel/dns", "cf_tunnel_dns_failed", &Broker::ensure_dns);
    add("POST", "/api/v1/cf-tunnel/dns/remove", "cf_tunnel_dns_remove_failed", &Broker::remove_dns);
    add("POST", "/api/v1/cf-tunnel/tunnels/remove", "cf_tunnel_remove_tunnel_failed", &Broker::remove_tunnel);
    add("GET", "/api/v1/cf-access/policies", "cf_access_policies_failed", &Broker::list_policies);
    add("GET", "/api/v1/cf-access/identity-providers", "cf_access_idps_failed", &Broker::list_providers);
    add("GET", "/api/v1/cf-access/policies/:id", "cf_access_policy_failed", &Broker::read_policy);
    add("PUT", "/api/v1/cf-access/policies/:id/members", "cf_access_policy_members_failed", &Broker::replace_members);
    add("POST", "/api/v1/cf-access/apps", "cf_access_app_failed", &Broker::ensure_app);
    add("POST", "/api/v1/cf-access/apps/remove", "cf_access_app_remove_failed", &Broker::remove_app);
    add("GET", "/api/v1/cf-access/apps/token-header", "cf_access_token_header_failed", &Broker::read_token_header);
    add("PUT", "/api/v1/cf-access/apps/token-header", "cf_access_token_header_failed", &Broker::change_token_header);
}

} // namespace excubitor::backend
