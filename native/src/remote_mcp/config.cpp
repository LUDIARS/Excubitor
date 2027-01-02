// Domain: mcp-server
#include "remote_mcp/config.hpp"

#include "backend/access_jwt.hpp"
#include "catalog/zod.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <optional>
#include <regex>
#include <utility>
#include <stdexcept>

namespace excubitor::remote_mcp {
namespace {

bool is_email(const Json& value) {
    const std::string text = value.get<std::string>();
    if (text.size() > 320) return false;
    static const std::regex email(R"([^\s@]+@[^\s@]+\.[^\s@]+)");
    return std::regex_match(text, email);
}

bool is_url(const Json& value) { return lapilli::url::parse(value.get<std::string>()).has_value(); }

bool is_public_base(const Json& value) {
    const std::string text = value.get<std::string>();
    return is_url(value) && text.starts_with("https://") && !text.ends_with("/");
}

bool are_service_keys(const Json& value) {
    static const std::regex key(R"(\*|[a-z0-9][a-z0-9._-]{0,63})");
    for (const auto& [name, actions] : value.items()) {
        if (name.size() > 64 || !std::regex_match(name, key)) return false;
    }
    return true;
}

zod::SchemaPtr emails_schema() { return zod::array(zod::string(), 1); }

/** What zod's .max(4) and .email() refine on top of emails_schema(), with its words. */
std::optional<std::string> email_problem(const Json& list) {
    if (list.size() > 4) return "Array must contain at most 4 element(s)";
    for (const Json& one : list) {
        if (!is_email(one)) return "Invalid email";
    }
    return std::nullopt;
}

zod::SchemaPtr whole(double min, double max, int fallback) {
    zod::NumberRules rules;
    rules.integer = true;
    rules.min = min;
    rules.max = max;
    return zod::with_default(zod::number(rules), fallback);
}

const zod::Schema& section_schema() {
    static const zod::SchemaPtr schema = [] {
        const Json none = Json::array();
        const Json empty = Json::object();
        const auto name = zod::string({.min = 1, .max = 128});
        const double most = 2147483647;
        return zod::object({
            {"public_base_url", zod::string()},
            {"client_id", zod::string({.min = 8, .max = 128})},
            {"redirect_uris", zod::with_default(zod::array(zod::string(), 1),
                                                lapilli::json::parse("[\"https://claude.ai/api/mcp/auth_callback\"]"))},
            {"allowed_emails", zod::optional(emails_schema())},
            {"access", zod::optional(zod::object({{"team_domain", zod::string({.min = 1})}, {"audience", zod::string({.min = 1})}}))},
            {"identity", zod::with_default(zod::enumeration({"access", "cernere"}), "access")},
            {"cernere", zod::optional(zod::object({{"issuer", zod::string()},
                                                   {"client_id", zod::string({.min = 1, .max = 128})},
                                                   {"allowed_subjects", zod::with_default(zod::array(zod::string({.min = 1, .max = 128})), none)},
                                                   {"backchannel_url", zod::optional(zod::string())}}))},
            {"access_token_ttl_sec", whole(60, 3600, 600)},
            {"refresh_token_ttl_sec", whole(3600, 90 * 86400, 30 * 86400)},
            {"control_timeout_sec", whole(10, 230, 200)},
            {"db_path", zod::with_default(zod::string({.min = 1}), "data/remote-mcp.sqlite")},
            {"allowed_services",
             zod::with_default(zod::record(zod::array(zod::enumeration({"start", "stop", "restart"}), 1)), empty)},
            {"spawn", zod::with_default(zod::object({{"templates", zod::with_default(zod::array(name), none)}, {"projects", zod::with_default(zod::array(name), none)}}), empty)},
            {"rate_limits", zod::with_default(zod::object({{"read", whole(1, most, 60)}, {"control", whole(1, most, 10)}, {"spawn", whole(1, most, 3)}, {"oauth", whole(1, most, 30)}}), empty)},
        });
    }();
    return *schema;
}

std::vector<std::string> texts(const Json& list) { return list.get<std::vector<std::string>>(); }

std::vector<std::string> emails_from_env(const env::Reader& env) {
    const std::string raw = lapilli::text::js_trim(env.get("EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS").value_or(""));
    if (raw.empty()) {
        throw std::runtime_error("allowed emails are not set: put remote_mcp.allowed_emails or env EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS (Vault)");
    }
    Json list = Json::array();
    for (std::size_t at = 0; at <= raw.size();) {
        const std::size_t end = std::min(raw.find(',', at), raw.size());
        const std::string one = lapilli::text::js_trim(raw.substr(at, end - at));
        if (!one.empty()) list.push_back(one);
        at = end + 1;
    }
    zod::Context context;
    const auto parsed = zod::safe_parse(*emails_schema(), list, context);
    if (!parsed || email_problem(*parsed)) throw std::runtime_error("EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS must be 1-4 comma separated emails");
    return texts(*parsed);
}

std::pair<std::string, std::string> access_from_env(const env::Reader& env) {
    const std::string missing =
        "Cloudflare Access is not set: create the Access app via /api/v1/cf-access/apps (service excubitor-remote-mcp) or put remote_mcp.access";
    const std::string raw = env.get("EXCUBITOR_SERVICE_CONFIG_JSON").value_or("");
    if (raw.empty()) throw std::runtime_error(missing);
    const auto parsed = lapilli::json::try_parse(raw, {}, nullptr);
    if (!parsed) throw std::runtime_error("EXCUBITOR_SERVICE_CONFIG_JSON is not valid JSON");
    if (!parsed->is_object() || !parsed->contains("cloudflareAccess") || !backend::access_issuer((*parsed)["cloudflareAccess"])) throw std::runtime_error(missing);
    const Json& access = (*parsed)["cloudflareAccess"];
    return {lapilli::text::ascii_lower(lapilli::text::js_trim(access["teamDomain"].get<std::string>())),
            lapilli::text::ascii_lower(lapilli::text::js_trim(access["audience"].get<std::string>()))};
}

bool is_loopback_http(const std::string& value) {
    const auto url = lapilli::url::parse(value);
    return url && url->protocol == "http:" && (url->hostname == "127.0.0.1" || url->hostname == "localhost" || url->hostname == "[::1]");
}

/** EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS, or none when it is not set. */
std::vector<std::string> optional_emails_from_env(const env::Reader& env) {
    if (lapilli::text::js_trim(env.get("EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS").value_or("")).empty()) return {};
    return emails_from_env(env);
}

std::string loopback_url(const char* name, const env::Reader& env) {
    std::string value = env.get(name).value_or("");
    if (value.empty()) throw std::runtime_error(std::string(name) + " is not set (Excubitor injects it from the catalog topology)");
    const auto url = lapilli::url::parse(value);
    if (!url || url->protocol != "http:" || (url->hostname != "127.0.0.1" && url->hostname != "localhost" && url->hostname != "[::1]")) {
        throw std::runtime_error(std::string(name) + " must be a loopback http URL");
    }
    if (value.ends_with("/")) value.pop_back();
    return value;
}

} // namespace

Config parse_section(const Json& raw, const env::Reader& env) {
    if (raw.is_null()) throw std::runtime_error("remote_mcp: section is missing in the Excubitor runtime config");
    zod::Context context;
    const auto parsed = zod::safe_parse(section_schema(), raw, context);
    if (!parsed) throw std::runtime_error("remote_mcp: " + context.first_issue().value_or("invalid"));
    const Json& section = *parsed;
    // The refinements zod runs after the shape, in the order of the fields.
    if (!is_public_base(section["public_base_url"])) throw std::runtime_error("remote_mcp: public_base_url must be https:// without a trailing slash");
    for (const Json& uri : section["redirect_uris"]) {
        if (!is_url(uri)) throw std::runtime_error("remote_mcp: Invalid url");
    }
    if (section.contains("allowed_emails")) {
        if (const auto problem = email_problem(section["allowed_emails"])) throw std::runtime_error("remote_mcp: " + *problem);
    }
    if (!are_service_keys(section["allowed_services"])) throw std::runtime_error("remote_mcp: Invalid");
    Config out;
    out.public_base_url = section["public_base_url"].get<std::string>();
    out.client_id = section["client_id"].get<std::string>();
    out.redirect_uris = texts(section["redirect_uris"]);
    if (section["identity"] == "cernere") {
        // Cloudflare Access is not read at all: the CloudFront entrance has none, and a header of that name proves nothing there.
        out.identity = IdentitySource::cernere;
        if (!section.contains("cernere")) throw std::runtime_error("remote_mcp: identity cernere needs the cernere section (issuer, client_id, allowed_subjects)");
        const Json& cr = section["cernere"];
        if (!is_public_base(cr["issuer"])) throw std::runtime_error("remote_mcp: cernere.issuer must be https:// without a trailing slash");
        out.cernere.issuer = cr["issuer"].get<std::string>();
        out.cernere.client_id = cr["client_id"].get<std::string>();
        out.cernere.allowed_subjects = texts(cr["allowed_subjects"]);
        if (out.cernere.allowed_subjects.size() > 4) throw std::runtime_error("remote_mcp: cernere.allowed_subjects must hold at most 4");
        if (cr.contains("backchannel_url")) {
            std::string back = cr["backchannel_url"].get<std::string>();
            if (!is_loopback_http(back)) throw std::runtime_error("remote_mcp: cernere.backchannel_url must be a loopback http URL");
            if (back.ends_with("/")) back.pop_back();
            out.cernere.backchannel_url = back;
        }
        out.allowed_emails = section.contains("allowed_emails") ? texts(section["allowed_emails"]) : optional_emails_from_env(env);
        if (out.cernere.allowed_subjects.empty() && out.allowed_emails.empty()) {
            throw std::runtime_error("remote_mcp: nobody may log in: put cernere.allowed_subjects or allowed_emails (verified at Cernere)");
        }
    } else {
        out.allowed_emails = section.contains("allowed_emails") ? texts(section["allowed_emails"]) : emails_from_env(env);
        if (section.contains("access")) {
            out.access_team_domain = section["access"]["team_domain"].get<std::string>();
            out.access_audience = section["access"]["audience"].get<std::string>();
        } else {
            const auto access = access_from_env(env);
            out.access_team_domain = access.first;
            out.access_audience = access.second;
        }
    }
    out.access_token_ttl_sec = section["access_token_ttl_sec"].get<int>();
    out.refresh_token_ttl_sec = section["refresh_token_ttl_sec"].get<int>();
    out.control_timeout_sec = section["control_timeout_sec"].get<int>();
    out.db_path = section["db_path"].get<std::string>();
    const Json& services = section["allowed_services"];
    for (const auto& [code, actions] : services.items()) out.allowed_services[code] = texts(actions);
    out.spawn_templates = texts(section["spawn"]["templates"]);
    out.spawn_projects = texts(section["spawn"]["projects"]);
    const Json& limits = section["rate_limits"];
    out.rate_limits = {limits["read"].get<int>(), limits["control"].get<int>(), limits["spawn"].get<int>(), limits["oauth"].get<int>()};
    return out;
}

Config load_config(const Json& raw, const env::Reader& env) {
    Config out = parse_section(raw, env);
    out.client_secret = env.get("EXCUBITOR_REMOTE_MCP_CLIENT_SECRET").value_or("");
    if (lapilli::text::to_utf16(out.client_secret).size() < 32) throw std::runtime_error("EXCUBITOR_REMOTE_MCP_CLIENT_SECRET must be set (32+ chars, from Vault)");
    const std::string port = env.get("EXCUBITOR_REMOTE_MCP_PORT").value_or("");
    if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos || std::stoi(port) < 1 || std::stoi(port) > 65535) {
        throw std::runtime_error("EXCUBITOR_REMOTE_MCP_PORT is not set (Excubitor injects it from the catalog)");
    }
    out.listen_port = std::stoi(port);
    if (out.identity == IdentitySource::cernere) {
        out.cernere.client_secret = env.get("EXCUBITOR_REMOTE_MCP_CERNERE_CLIENT_SECRET").value_or("");
        if (lapilli::text::to_utf16(out.cernere.client_secret).size() < 16) {
            throw std::runtime_error("EXCUBITOR_REMOTE_MCP_CERNERE_CLIENT_SECRET must be set (the secret Cernere gave this client, from Vault)");
        }
    }
    out.excubitor_url = loopback_url("EXCUBITOR_URL", env);
    if (!out.spawn_templates.empty()) {
        const std::string token = lapilli::text::js_trim(env.get("CONCORDIA_REMOTE_CALLER_TOKEN").value_or(""));
        if (lapilli::text::to_utf16(token).size() < 32) {
            throw std::runtime_error("CONCORDIA_REMOTE_CALLER_TOKEN must be set (32+ chars, from Vault, same value as Concordia) when remote_mcp.spawn.templates is not empty");
        }
        out.concordia_caller_token = token;
        out.concordia_url = loopback_url("CONCORDIA_URL", env);
    }
    return out;
}

std::string db_path_of(const Json& raw) {
    if (raw.is_object() && raw.contains("db_path") && raw["db_path"].is_string() && !raw["db_path"].get<std::string>().empty()) return raw["db_path"].get<std::string>();
    return Config{}.db_path;
}

} // namespace excubitor::remote_mcp
