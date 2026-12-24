// Domain: intrusion
#include "intrusion/tunnel_rules.hpp"

#include "common/json_fields.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <regex>
#include <stdexcept>

namespace excubitor::intrusion {
namespace {

using fields::text_or_empty;
using lapilli::json::stringify;

bool contains(const std::vector<std::string>& list, const std::string& item) { return std::find(list.begin(), list.end(), item) != list.end(); }

/** "" for the rule of everything else. */
std::string host_of(const Json& rule) { return lapilli::text::ascii_lower(text_or_empty(rule, "hostname")); }

std::string without_last_slash(const std::string& text) { return text.ends_with('/') ? text.substr(0, text.size() - 1) : text; }

const Route* route_of(const std::vector<Route>& routes, const Json& rule) {
    const auto found = std::find_if(routes.begin(), routes.end(), [&rule](const Route& route) { return is_rule_of(rule, route); });
    return found == routes.end() ? nullptr : &*found;
}

long long rules_of(const Json& ingress, const Route& route) {
    return std::count_if(ingress.begin(), ingress.end(), [&route](const Json& rule) { return is_rule_of(rule, route); });
}

/** Whether only the gateway answers for the host, with each route once. */
bool is_exclusive(const Json& ingress, const Json& general, const Config& config, const std::string& host, const std::string& gateway) {
    std::vector<Route> routes;
    std::copy_if(config.routes.begin(), config.routes.end(), std::back_inserter(routes), [&host](const Route& route) { return route.hostname == host; });
    for (const Json& rule : ingress) {
        if (host_of(rule) != host) continue;
        const Route* route = route_of(routes, rule);
        if (route == nullptr || without_last_slash(text_or_empty(rule, "service")) != gateway) return false;
        const Json header = origin_option(origin_options(rule), general, "httpHostHeader");
        if ((header.is_null() ? Json(host) : header) != Json(route->key())) return false;
    }
    return std::all_of(routes.begin(), routes.end(), [&ingress](const Route& route) { return rules_of(ingress, route) == 1; });
}

void contain(const TunnelControl& api, const TunnelHosts& tunnel, const std::vector<std::string>& allowed,
             const std::function<void(const std::string& tunnel, const Json& before)>& keep) {
    for (const std::string& host : tunnel.hostnames) {
        if (!contains(allowed, host)) throw std::runtime_error("hostname not authorized");
    }
    Json before = api.read(tunnel.id);
    const Json ingress = blocked_ingress(fields::list(before, "ingress"), tunnel.hostnames);
    if (stringify(ingress) != stringify(fields::list(before, "ingress"))) {
        keep(tunnel.id, before);
        before["ingress"] = ingress;
        api.write(tunnel.id, before);
    }
    const Json after = api.read(tunnel.id);
    if (stringify(blocked_ingress(fields::list(after, "ingress"), tunnel.hostnames)) != stringify(fields::list(after, "ingress"))) {
        throw std::runtime_error("containment readback mismatch");
    }
}

} // namespace

bool is_rule_of(const Json& rule, const Route& route) { return host_of(rule) == route.hostname && text_or_empty(rule, "path") == route.path; }

Json origin_options(const Json& rule) {
    const auto found = rule.find("originRequest");
    if (found == rule.end()) return Json::object();
    if (!found->is_object()) throw std::runtime_error("invalid originRequest");
    return *found;
}

Json origin_option(const Json& own, const Json& general, const char* key) {
    if (const Json* value = fields::member(own, key)) return *value;
    const Json* value = fields::member(general, key);
    return value == nullptr ? Json(nullptr) : *value;
}

Json blocked_ingress(const Json& ingress, const std::vector<std::string>& hosts) {
    if (ingress.empty() || !host_of(ingress.back()).empty()) throw std::runtime_error("missing terminal catch-all");
    for (const std::string& host : hosts) {
        if (std::none_of(ingress.begin(), ingress.end(), [&host](const Json& rule) { return host_of(rule) == host; })) {
            throw std::runtime_error("configured hostname missing");
        }
    }
    Json out = ingress;
    for (Json& rule : out) {
        if (contains(hosts, host_of(rule))) rule["service"] = "http_status:503";
    }
    return out;
}

void contain_tunnels(const TunnelControl& api, const Config& config, const std::vector<std::string>& allowed,
                     const std::function<void(const std::string& tunnel, const Json& before)>& keep) {
    bool failed = false;
    for (const TunnelHosts& tunnel : config.tunnels) {
        try {
            contain(api, tunnel, allowed, keep);
        } catch (const std::exception&) {
            failed = true;
        }
    }
    if (failed) throw std::runtime_error("one or more configured tunnels could not be confirmed blocked");
}

Json verify_coverage(const TunnelControl& api, const Config& config, int gateway_port) {
    const std::string gateway = "http://127.0.0.1:" + std::to_string(gateway_port);
    static const std::regex kFallback("^http_status:(404|503)$");
    Json gaps = Json::array();
    for (const TunnelHosts& tunnel : config.tunnels) {
        const Json current = api.read(tunnel.id);
        const Json& ingress = fields::list(current, "ingress");
        const Json general = origin_options(current);
        for (const std::string& host : tunnel.hostnames) {
            if (!is_exclusive(ingress, general, config, host, gateway)) gaps.push_back("gateway_not_exclusive:" + host);
        }
        const bool uncovered = std::any_of(ingress.begin(), ingress.end(), [&tunnel](const Json& rule) {
            const std::string host = host_of(rule);
            return !host.empty() && !contains(tunnel.hostnames, host) && !text_or_empty(rule, "service").starts_with("http_status:");
        });
        if (uncovered) gaps.push_back("uncovered_routes:" + tunnel.id);
        const bool closed = !ingress.empty() && host_of(ingress.back()).empty() && std::regex_match(text_or_empty(ingress.back(), "service"), kFallback);
        if (!closed) gaps.push_back("unsafe_fallback:" + tunnel.id);
    }
    Json out = Json::object();
    out["state"] = gaps.empty() ? "configured_tunnels_verified" : "incomplete";
    out["gaps"] = gaps;
    return out;
}

Json plan_gateway_routes(const Json& before, const std::vector<Route>& all, const TunnelHosts& tunnel, int port) {
    std::vector<Route> routes;
    std::copy_if(all.begin(), all.end(), std::back_inserter(routes), [&tunnel](const Route& route) { return contains(tunnel.hostnames, route.hostname); });
    const Json general = origin_options(before);
    Json ingress = fields::list(before, "ingress");
    for (const Route& route : routes) {
        if (rules_of(ingress, route) != 1) throw std::runtime_error("ambiguous or missing public rule");
    }
    for (Json& rule : ingress) {
        const Route* route = route_of(routes, rule);
        if (route == nullptr) continue;
        auto original = lapilli::url::parse(text_or_empty(rule, "service"));
        if (original && original->hostname == "localhost") original->hostname = "127.0.0.1";
        const auto expected = lapilli::url::parse(route->origin);
        Json options = origin_options(rule);
        const Json header = origin_option(options, general, "httpHostHeader");
        const bool same_host = (header.is_null() ? Json(route->hostname) : header) == Json(route->origin_host());
        if (!original || !expected || original->href() != expected->href() || !same_host) throw std::runtime_error("origin inventory changed");
        rule["service"] = "http://127.0.0.1:" + std::to_string(port);
        options["httpHostHeader"] = route->key();
        rule["originRequest"] = options;
    }
    Json out = before;
    out["ingress"] = ingress;
    return out;
}

} // namespace excubitor::intrusion
