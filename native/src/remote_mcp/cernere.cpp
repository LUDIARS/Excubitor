// Domain: mcp-server
#include "remote_mcp/cernere.hpp"

#include "remote_mcp/token_store.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <chrono>
#include <utility>

namespace excubitor::remote_mcp {
namespace {

using lapilli::Json;

constexpr std::size_t kMostBody = 256 * 1024;
/** Seconds of clock difference allowed on exp and iat. */
constexpr double kSkew = 60;
/** An id_token issued longer ago than this is not a fresh login. */
constexpr double kMostAge = 10 * 60;

std::string text_of(const Json& object, const char* name) {
    const auto found = object.find(name);
    return found != object.end() && found->is_string() ? found->get<std::string>() : std::string();
}

std::string basic(const std::string& id, const std::string& secret) {
    // RFC 6749 §2.3.1: form-encoded, then Basic.
    const auto part = [](const std::string& text) { return lapilli::url::encode_uri_component(text); };
    return "Basic " + lapilli::crypto::base64_encode(part(id) + ":" + part(secret));
}

const char* reason_of(backend::AccessError error) {
    using enum backend::AccessError;
    switch (error) {
    case malformed: return "id_token_malformed";
    case unsupported_alg: return "id_token_unsupported_alg";
    case unknown_key: return "id_token_unknown_key";
    case bad_signature: return "id_token_bad_signature";
    default: return "id_token_unavailable";
    }
}

} // namespace

lapilli::http::ClientResponse fetch_cernere(const Config& config, lapilli::http::ClientRequest request) {
    request.redirect = lapilli::http::RedirectMode::error;
    // The backchannel is loopback by the config; anything else is the public name and must stay on public addresses.
    const bool back = config.cernere.backchannel_url && request.url.starts_with(*config.cernere.backchannel_url + "/");
    request.address_policy = back ? lapilli::http::AddressPolicy::allow : lapilli::http::AddressPolicy::public_only;
    request.connect_timeout = request.timeout = std::chrono::seconds(5);
    request.max_body = kMostBody;
    request.user_agent = "excubitor-remote-mcp";
    return lapilli::http::fetch(request);
}

std::string cookie_value(const std::optional<std::string>& header, const std::string& name) {
    if (!header) return "";
    const std::string& text = *header;
    for (std::size_t at = 0; at < text.size();) {
        const std::size_t end = std::min(text.find(';', at), text.size());
        const std::string one = lapilli::text::js_trim(text.substr(at, end - at));
        if (one.size() > name.size() && one.compare(0, name.size(), name) == 0 && one[name.size()] == '=') return one.substr(name.size() + 1);
        at = end + 1;
    }
    return "";
}

CernereLogin::CernereLogin(Config config, HttpFetch fetch, Clock now_ms)
    : config_(std::move(config)), fetch_(std::move(fetch)), now_ms_(std::move(now_ms)) {
    // Cernere's discovery puts every endpoint at <issuer> + a fixed path (app/oidc_scopes.cpp), so none is read from an answer.
    keys_ = backend::cached_access_keys(config_.cernere.issuer, [this] { return keys_document(); });
}

std::string CernereLogin::server_url(const std::string& path) const {
    return config_.cernere.backchannel_url.value_or(config_.cernere.issuer) + path;
}

Json CernereLogin::keys_document() const {
    lapilli::http::ClientRequest request;
    request.url = server_url("/.well-known/jwks.json");
    const auto response = fetch_(request);
    if (response.status < 200 || response.status >= 300) return Json::object();
    return response.json({kMostBody, 8192, 16});
}

std::string CernereLogin::authorize_url(const std::string& state, const std::string& nonce, const std::string& verifier) const {
    const std::string challenge = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier));
    lapilli::url::QueryList query = {{"response_type", "code"},
                                     {"client_id", config_.cernere.client_id},
                                     {"redirect_uri", config_.public_base_url + kCernereCallbackPath},
                                     {"scope", "openid email"},
                                     {"state", state},
                                     {"nonce", nonce},
                                     {"code_challenge", challenge},
                                     {"code_challenge_method", "S256"}};
    return config_.cernere.issuer + "/oidc/authorize?" + lapilli::url::serialize_query(query);
}

CernereIdentity CernereLogin::finish(const std::string& code, const LoginAttempt& attempt) const {
    if (code.empty() || code.size() > 512) return {std::nullopt, "code_missing", ""};
    lapilli::http::ClientRequest request;
    request.method = "POST";
    request.url = server_url("/oidc/token");
    request.headers = {{"content-type", "application/x-www-form-urlencoded"},
                       {"accept", "application/json"},
                       {"authorization", basic(config_.cernere.client_id, config_.cernere.client_secret)}};
    request.body = lapilli::url::serialize_query({{"grant_type", "authorization_code"},
                                                  {"code", code},
                                                  {"redirect_uri", config_.public_base_url + kCernereCallbackPath},
                                                  {"code_verifier", attempt.verifier}});
    lapilli::http::ClientResponse answer;
    try {
        answer = fetch_(request);
    } catch (const std::exception&) {
        return {std::nullopt, "cernere_unreachable", ""};
    }
    if (answer.status < 200 || answer.status >= 300) return {std::nullopt, "token_refused_" + std::to_string(answer.status), ""};
    Json body;
    try {
        body = answer.json({kMostBody, 64, 16});
    } catch (const std::exception&) {
        return {std::nullopt, "token_malformed", ""};
    }
    const std::string id_token = body.is_object() ? text_of(body, "id_token") : "";
    if (id_token.empty()) return {std::nullopt, "id_token_missing", ""};

    auto checked = backend::verified_claims(id_token, config_.cernere.issuer, keys_);
    if (const auto* error = std::get_if<backend::AccessError>(&checked)) return {std::nullopt, reason_of(*error), ""};
    const Json claims = std::get<Json>(std::move(checked));
    if (text_of(claims, "iss") != config_.cernere.issuer) return {std::nullopt, "id_token_bad_issuer", ""};
    const auto aud = claims.find("aud");
    const auto ours = [this](const Json& one) { return one.is_string() && one.get<std::string>() == config_.cernere.client_id; };
    if (aud == claims.end() || !(aud->is_array() ? (aud->size() == 1 && ours(aud->at(0))) : ours(*aud))) return {std::nullopt, "id_token_bad_audience", ""};
    if (claims.contains("azp") && text_of(claims, "azp") != config_.cernere.client_id) return {std::nullopt, "id_token_bad_audience", ""};
    const double now = static_cast<double>(now_ms_()) / 1000;
    const auto exp = claims.find("exp");
    if (exp == claims.end() || !exp->is_number() || exp->get<double>() + kSkew < now) return {std::nullopt, "id_token_expired", ""};
    const auto iat = claims.find("iat");
    if (iat != claims.end() && (!iat->is_number() || iat->get<double>() - kSkew > now || iat->get<double>() + kMostAge < now)) {
        return {std::nullopt, "id_token_stale", ""};
    }
    if (!same_secret(text_of(claims, "nonce"), attempt.nonce)) return {std::nullopt, "id_token_bad_nonce", ""};
    const std::string subject = text_of(claims, "sub");
    if (subject.empty()) return {std::nullopt, "id_token_no_subject", ""};

    const auto& subjects = config_.cernere.allowed_subjects;
    if (std::find(subjects.begin(), subjects.end(), subject) != subjects.end()) return {"cr:" + subject, "", ""};
    // A mail counts only when Cernere says it is verified.
    const std::string email = lapilli::text::ascii_lower(text_of(claims, "email"));
    const auto verified = claims.find("email_verified");
    if (!email.empty() && verified != claims.end() && verified->is_boolean() && verified->get<bool>()) {
        for (const std::string& allowed : config_.allowed_emails) {
            if (lapilli::text::ascii_lower(allowed) == email) return {email, "", ""};
        }
    }
    return {std::nullopt, "subject_not_allowed", subject};
}

} // namespace excubitor::remote_mcp
