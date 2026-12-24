// Domain: secrets
#include "process/launch_credential.hpp"
#include "common/number_text.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/url.hpp>

#include <regex>
#include <set>
#include <stdexcept>

namespace excubitor::process {
namespace {

using lapilli::Json;

std::string trim(const std::string& text) {
    const char* space = " \t\r\n\f\v";
    const std::size_t begin = text.find_first_not_of(space);
    if (begin == std::string::npos) return {};
    return text.substr(begin, text.find_last_not_of(space) - begin + 1);
}

std::string require_env(const EnvList& env, const std::string& key) {
    const std::string value = trim(lookup_env(env, key).value_or(""));
    if (value.empty()) throw std::runtime_error("service launch credential issuance requires env " + key);
    return value;
}

/** crypto.randomUUID(). */
std::string random_uuid() {
    std::string hex = lapilli::crypto::random_hex(16);
    hex[12] = '4';
    const char variant[] = "89ab";
    hex[16] = variant[static_cast<unsigned char>(hex[16]) % 4];
    return hex.substr(0, 8) + "-" + hex.substr(8, 4) + "-" + hex.substr(12, 4) + "-" + hex.substr(16, 4) + "-" + hex.substr(20);
}

/** zod 3's z.string().uuid(). */
bool is_uuid(const Json& value) {
    static const std::regex pattern("^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$");
    return value.is_string() && std::regex_match(value.get<std::string>(), pattern);
}

/** zod 3's z.string().datetime(): a valid calendar date, then HH:MM[:SS[.fff]] and Z. */
bool is_datetime(const Json& value) {
    static const std::regex pattern(
        "^((\\d\\d[2468][048]|\\d\\d[13579][26]|\\d\\d0[48]|[02468][048]00|[13579][26]00)-02-29|\\d{4}-((0[13578]|1[02])-"
        "(0[1-9]|[12]\\d|3[01])|(0[469]|11)-(0[1-9]|[12]\\d|30)|(02)-(0[1-9]|1\\d|2[0-8])))T([01]\\d|2[0-3]):[0-5]\\d(:[0-5]\\d("
        "\\.\\d+)?)?(Z)$");
    return value.is_string() && std::regex_match(value.get<std::string>(), pattern);
}

bool non_empty_string(const Json& value) { return value.is_string() && !value.get<std::string>().empty(); }

struct CredentialResponse {
    std::string target_project_key;
    std::string launch_id;
    std::string client_id;
    std::vector<std::string> admin_user_ids;
};

/** responseSchema (strict): every key present with its type, nothing else. */
std::optional<CredentialResponse> parse_response(const Json& body) {
    if (!body.is_object()) return std::nullopt;
    static const std::set<std::string> keys{"targetProjectKey", "launchId", "clientId", "adminUserIds", "issuedAt", "idempotent"};
    for (auto it = body.begin(); it != body.end(); ++it) {
        if (!keys.count(it.key())) return std::nullopt;
    }
    for (const std::string& key : keys) {
        if (!body.contains(key)) return std::nullopt;
    }
    const Json& admins = body.at("adminUserIds");
    if (!non_empty_string(body.at("targetProjectKey")) || !is_uuid(body.at("launchId")) || !non_empty_string(body.at("clientId")) ||
        !admins.is_array() || admins.empty() || !is_datetime(body.at("issuedAt")) || !body.at("idempotent").is_boolean()) {
        return std::nullopt;
    }
    CredentialResponse out{body.at("targetProjectKey").get<std::string>(), body.at("launchId").get<std::string>(),
                           body.at("clientId").get<std::string>(), {}};
    for (const Json& admin : admins) {
        if (!is_uuid(admin)) return std::nullopt;
        out.admin_user_ids.push_back(admin.get<std::string>());
    }
    return out;
}

bool retryable(int status) { return status == 429 || status >= 500; }

lapilli::http::ClientResponse request_credential(const std::string& endpoint, const std::string& body,
                                                 const LaunchCredentialOptions& options, const std::string& code) {
    if (!options.fetch) {
        throw std::runtime_error("Cernere launch credential issuance failed for " + code + ": network or timeout error");
    }
    for (int attempt = 1; attempt <= options.max_attempts; ++attempt) {
        lapilli::http::ClientRequest request;
        request.method = "POST";
        request.url = endpoint;
        request.headers = {{"content-type", "application/json"}};
        request.body = body;
        request.timeout = options.timeout;
        request.connect_timeout = options.timeout;
        std::optional<lapilli::http::ClientResponse> response;
        try {
            response = options.fetch(request);
        } catch (const std::exception&) {
            if (attempt == options.max_attempts) {
                throw std::runtime_error("Cernere launch credential issuance failed for " + code + ": network or timeout error");
            }
            continue;
        }
        if (response->ok()) return *response;
        if (!retryable(response->status) || attempt == options.max_attempts) {
            throw std::runtime_error("Cernere launch credential issuance failed for " + code + ": HTTP " +
                                     std::to_string(response->status));
        }
    }
    throw std::runtime_error("Cernere launch credential issuance failed for " + code);
}

} // namespace

bool is_tailscale_ipv4(const std::string& hostname) {
    static const std::regex octet("^\\d{1,3}$");
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const std::size_t dot = hostname.find('.', start);
        parts.push_back(hostname.substr(start, dot == std::string::npos ? std::string::npos : dot - start));
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
    if (parts.size() != 4) return false;
    for (const std::string& part : parts) {
        if (!std::regex_match(part, octet) || require_integer<int>(part) > 255) return false;
    }
    const int first = require_integer<int>(parts[0]);
    const int second = require_integer<int>(parts[1]);
    return first == 100 && second >= 64 && second <= 127;
}

std::string normalize_cernere_base_url(const std::string& value) {
    const auto url = lapilli::url::parse(value);
    if (!url) throw std::runtime_error("CERNERE_BASE_URL must be a valid absolute URL");
    const bool loopback = url->hostname == "localhost" || url->hostname == "127.0.0.1" || url->hostname == "[::1]";
    const bool plain_http_allowed = loopback || is_tailscale_ipv4(url->hostname);
    if (url->protocol != "https:" && !(url->protocol == "http:" && plain_http_allowed)) {
        throw std::runtime_error("CERNERE_BASE_URL must use HTTPS except for loopback or Tailscale (100.64.0.0/10)");
    }
    if (!url->username.empty() || !url->password.empty() || !url->search.empty() || !url->hash.empty()) {
        throw std::runtime_error("CERNERE_BASE_URL must not contain credentials, query, or fragment");
    }
    std::string href = url->href();
    while (!href.empty() && href.back() == '/') href.pop_back();
    return href;
}

EnvList prepare_spawn_env(const Json& service, const EnvList& base, const LaunchCredentialOptions& options) {
    const auto config = service.find("cernere_launch_credentials");
    if (config == service.end() || !config->is_object()) return base;
    const auto field = [&](const char* key) {
        const auto found = config->find(key);
        return found != config->end() && found->is_string() ? found->get<std::string>() : std::string();
    };
    const auto code_field = service.find("code");
    const std::string code = code_field != service.end() && code_field->is_string() ? code_field->get<std::string>() : "";
    const std::string id_env = field("issuer_client_id_env");
    const std::string secret_env = field("issuer_client_secret_env");
    const std::string target_project = field("target_project");

    const std::string base_url = normalize_cernere_base_url(require_env(base, "CERNERE_BASE_URL"));
    const std::string issuer_id = require_env(base, id_env);
    const std::string issuer_secret = require_env(base, secret_env);
    const std::string launch_id = options.launch_id.value_or(random_uuid());
    const std::string target_secret =
        options.target_client_secret.value_or(lapilli::crypto::base64url_encode(lapilli::crypto::random_bytes(32)));
    if (options.timeout.count() <= 0) throw std::runtime_error("timeoutMs must be positive");
    if (options.max_attempts <= 0) throw std::runtime_error("maxAttempts must be positive");

    Json body = Json::object();
    body["client_id"] = issuer_id;
    body["client_secret"] = issuer_secret;
    body["target_project_key"] = target_project;
    body["launch_id"] = launch_id;
    body["target_client_secret"] = target_secret;
    const auto response =
        request_credential(base_url + "/api/auth/project-launch-credential", lapilli::json::stringify(body), options, code);

    const auto json = lapilli::json::try_parse(response.body);
    const auto parsed = json ? parse_response(*json) : std::nullopt;
    if (!parsed || parsed->target_project_key != target_project || parsed->launch_id != launch_id) {
        throw std::runtime_error("Cernere launch credential response is invalid for " + code);
    }

    EnvList child;
    for (const auto& entry : base) {
        if (entry.first == id_env || entry.first == secret_env) continue;
        child.push_back(entry);
    }
    std::string admins;
    for (const std::string& admin : parsed->admin_user_ids) admins += (admins.empty() ? "" : ",") + admin;
    const auto set = [&child](const std::string& name, const std::string& value) {
        for (auto& entry : child) {
            if (entry.first == name) {
                entry.second = value;
                return;
            }
        }
        child.emplace_back(name, value);
    };
    set("CERNERE_PROJECT_CLIENT_ID", parsed->client_id);
    set("CERNERE_PROJECT_CLIENT_SECRET", target_secret);
    set("CORPUS_ADMIN_IDS", admins);
    return child;
}

} // namespace excubitor::process
