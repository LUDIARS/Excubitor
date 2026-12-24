// Domain: intrusion
#include "intrusion/config.hpp"

#include "catalog/zod.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "common/number_text.hpp"
#include "netwatch/address.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <regex>
#include <set>
#include <stdexcept>
#include <utility>

namespace excubitor::intrusion {
namespace {

using namespace zod;

const char* const kUuid = "^[0-9a-fA-F]{8}\\b-[0-9a-fA-F]{4}\\b-[0-9a-fA-F]{4}\\b-[0-9a-fA-F]{4}\\b-[0-9a-fA-F]{12}$";

SchemaPtr hostname() { return string({.pattern = "^(?=.{1,253}$)[a-z0-9](?:[a-z0-9.-]*[a-z0-9])?$"}); }

bool has_dot_segment(const Json& path) {
    const auto segments = lapilli::text::split(path.get<std::string>(), '/');
    return std::any_of(segments.begin(), segments.end(), [](const std::string& segment) { return segment == "." || segment == ".."; });
}

/** Literal prefixes, already decoded; never the whole site. */
SchemaPtr path_prefixes() {
    const auto prefix = string({.min = 2, .max = 256, .pattern = "^(?:\\/[A-Za-z0-9._~!$&'()+,;=:@-]+)+$"});
    return array(refined(prefix, [](const Json& path) { return !has_dot_segment(path); }, "dot segments are not allowed"), 1, 16);
}

/** Header names that say something about the caller; those every client sends do not. */
SchemaPtr header_names() {
    const auto known = [](const Json& name) {
        static const std::regex kEverywhere(
            "^(?:host|cf-.*|x-forwarded-.*|forwarded|user-agent|accept(?:-.*)?|connection|content-.*|cookie|origin|referer|upgrade)$");
        return !std::regex_match(name.get<std::string>(), kEverywhere);
    };
    return array(refined(string({.pattern = "^[!#$%&'*+.^_`|~0-9a-z-]{1,64}$"}), known, "header is sent by every client"), 1, 4);
}

bool is_narrow_range(const Json& value) {
    const std::string text = value.get<std::string>();
    const auto slash = text.find('/');
    const std::string digits = slash == std::string::npos ? "" : text.substr(slash + 1);
    if (digits.empty() || digits.size() > 3 || digits.find_first_not_of("0123456789") != std::string::npos) return false;
    const int prefix = require_integer<int>(digits);
    const int family = netwatch::ip_family(text.substr(0, slash));
    return (family == 4 && prefix >= 16 && prefix <= 32) || (family == 6 && prefix >= 32 && prefix <= 128);
}

SchemaPtr foreign_sources() {
    const auto is_url = [](const Json& text) { return lapilli::url::parse(text.get<std::string>()).has_value(); };
    return object({{"source", refined(string({.max = 512}), is_url, "Invalid url")},
                   {"cidrs", array(refined(string({.max = 64}), is_narrow_range, "CIDR must be IPv4 /16-/32 or IPv6 /32-/128"), 1, 16)},
                   {"paths", path_prefixes()}},
                  true);
}

SchemaPtr route() {
    const auto known_origin = [](const Json& origin) {
        const std::string text = origin.get<std::string>();
        return private_http_port(text).has_value() || is_cloudfront(text);
    };
    return object({{"hostname", hostname()},
                   {"routeKey", optional(string({.pattern = "^r-[a-z0-9-]{1,64}\\.intrusion\\.invalid$"}))},
                   {"path", optional(string({.min = 1, .max = 2048}))},
                   {"forwardHost", optional(string({.max = 259, .pattern = "^[a-zA-Z0-9.-]+(?::[0-9]{1,5})?$"}))},
                   {"service", string({.pattern = "^[a-z0-9_-]{1,64}$"})},
                   {"origin", refined(string(), known_origin, "unsupported origin")},
                   {"foreignCountryPaths", optional(path_prefixes())},
                   {"foreignCountryRequiredHeaders", optional(header_names())},
                   {"foreignCountrySources", optional(foreign_sources())},
                   {"adoptExisting", optional(object({{"tunnelId", string({.pattern = kUuid})}, {"sourceHash", string({.pattern = "^[a-f0-9]{64}$"})}}, true))}},
                  true);
}

const Schema& schema() {
    static const SchemaPtr kSchema = [] {
        const auto country = refined(string({.pattern = "^[A-Z]{2}$"}), [](const Json& code) { return code != "XX"; }, "Invalid input");
        Json japan = Json::array();
        japan.push_back("JP");
        return object({{"site", string({.pattern = "^[a-zA-Z0-9_-]{1,64}$"})},
                       {"allowedCountries", with_default(array(country, 1), japan)},
                       {"enforcement", optional(enumeration({"site-cutoff", "request-filter"}))},
                       {"requestsPerMinute", with_default(number({.integer = true, .min = 10, .max = 100000}), 600)},
                       {"authFailuresPerMinute", with_default(number({.integer = true, .min = 2, .max = 1000}), 20)},
                       {"routes", array(route(), 1, 200)},
                       {"tunnels", array(object({{"id", string({.pattern = kUuid})}, {"hostnames", array(hostname(), 1, 200)}}, true), 1, 20)}},
                      true);
    }();
    return *kSchema;
}

std::vector<std::string> texts(const Json& list) { return list.get<std::vector<std::string>>(); }

Route route_of(const Json& document) {
    Route out;
    out.document = document;
    out.hostname = fields::text_or_empty(document, "hostname");
    out.route_key = fields::text_or_empty(document, "routeKey");
    out.path = fields::text_or_empty(document, "path");
    out.forward_host = fields::text_or_empty(document, "forwardHost");
    out.service = fields::text_or_empty(document, "service");
    out.origin = fields::text_or_empty(document, "origin");
    out.foreign_paths = texts(fields::list(document, "foreignCountryPaths"));
    out.foreign_headers = texts(fields::list(document, "foreignCountryRequiredHeaders"));
    if (const Json* sources = fields::member(document, "foreignCountrySources")) {
        out.foreign_sources = ForeignSources{texts(sources->at("cidrs")), texts(sources->at("paths"))};
    }
    if (const Json* adopt = fields::member(document, "adoptExisting")) {
        out.adopt = Adoption{fields::text_or_empty(*adopt, "tunnelId"), fields::text_or_empty(*adopt, "sourceHash")};
    }
    return out;
}

/** What one value alone cannot tell (superRefine): the first problem. */
std::optional<std::string> contradiction(const Config& config) {
    std::set<std::string> keys;
    std::set<std::pair<std::string, std::string>> selectors;
    std::set<std::string> hosts;
    for (const Route& route : config.routes) {
        hosts.insert(route.hostname);
        if (!keys.insert(route.key()).second || !selectors.emplace(route.hostname, route.path).second) return "duplicate route identity";
    }
    std::set<std::string> ids;
    std::set<std::string> covered;
    for (const TunnelHosts& tunnel : config.tunnels) {
        if (!ids.insert(tunnel.id).second) return "duplicate tunnel ID";
        covered.insert(tunnel.hostnames.begin(), tunnel.hostnames.end());
    }
    for (const Route& route : config.routes) {
        if (!route.path.empty() && route.route_key.empty()) return "path-restricted routes require an internal route key";
        if (route.foreign_paths.empty() != route.foreign_headers.empty()) {
            return "foreignCountryPaths and foreignCountryRequiredHeaders must be set together";
        }
        if (is_cloudfront(route.origin) && !route.adopt) return "HTTPS origin requires existing-route adoption";
        if (!route.adopt) continue;
        const bool owned = std::any_of(config.tunnels.begin(), config.tunnels.end(), [&route](const TunnelHosts& tunnel) {
            return tunnel.id == route.adopt->tunnel_id && std::find(tunnel.hostnames.begin(), tunnel.hostnames.end(), route.hostname) != tunnel.hostnames.end();
        });
        if (route.route_key.empty() || !owned) return "adoption requires a route key and owning tunnel";
    }
    if (hosts != covered) return "tunnel and gateway hostname coverage must match";
    return std::nullopt;
}

} // namespace

std::optional<int> private_http_port(const std::string& origin) {
    static const std::regex kHttp("^http://([^/:?#]+):([0-9]{1,5})/?$", std::regex::icase);
    std::smatch parts;
    if (!std::regex_match(origin, parts, kHttp)) return std::nullopt;
    const auto address = netwatch::parse_ipv4(parts[1].str());
    const int port = require_integer<int>(parts[2].str());
    if (!address || port < 1 || port > 65535) return std::nullopt;
    const int a = (*address)[0];
    const int b = (*address)[1];
    const bool here = a == 127 || a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 100 && b >= 64 && b <= 127);
    return here ? std::optional(port) : std::nullopt;
}

bool is_cloudfront(const std::string& origin) {
    static const std::regex kCloudfront("^https://[a-z0-9-]+\\.cloudfront\\.net(?::443)?/?$");
    return std::regex_match(origin, kCloudfront);
}

Config parse_config(const Json& document) {
    Context context;
    const auto parsed = safe_parse(schema(), document, context);
    if (!parsed) throw std::runtime_error("intrusion config: " + context.first_issue().value_or("invalid"));
    Config out;
    out.site = fields::text_or_empty(*parsed, "site");
    out.allowed_countries = texts(parsed->at("allowedCountries"));
    out.request_filter = fields::text_or_empty(*parsed, "enforcement") == "request-filter";
    out.requests_per_minute = static_cast<long long>(*fields::number(*parsed, "requestsPerMinute"));
    out.auth_failures_per_minute = static_cast<long long>(*fields::number(*parsed, "authFailuresPerMinute"));
    for (const Json& route : parsed->at("routes")) out.routes.push_back(route_of(route));
    for (const Json& tunnel : parsed->at("tunnels")) out.tunnels.push_back({fields::text_or_empty(tunnel, "id"), texts(tunnel.at("hostnames"))});
    if (const auto problem = contradiction(out)) throw std::runtime_error("intrusion config: " + *problem);
    return out;
}

std::optional<Config> read_config(const env::Reader& env, const std::string& root) {
    const std::string chosen = lapilli::text::js_trim(env.get("EXCUBITOR_INTRUSION_CONFIG").value_or(""));
    const std::string path = node_path::resolve(root, chosen.empty() ? "data/intrusion-config.json" : chosen);
    const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(path), 16u << 20);
    if (file.status == lapilli::fs::ReadStatus::missing && chosen.empty()) return std::nullopt;
    if (file.status != lapilli::fs::ReadStatus::ok) throw std::runtime_error("intrusion config: " + file.error);
    return parse_config(lapilli::json::parse(file.bytes));
}

} // namespace excubitor::intrusion
