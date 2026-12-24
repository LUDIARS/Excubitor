// Domain: http-api
#include "security/cf_access_jwt.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/http/client.hpp>
#include <lapilli/text.hpp>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/param_build.h>

#include <chrono>
#include <cmath>
#include <regex>
#include <vector>

namespace excubitor::security {

using lapilli::Json;

namespace {

constexpr std::int64_t kClockSkewSec = 60;
constexpr std::int64_t kKeysTtlMs = 60 * 60 * 1000;
constexpr std::int64_t kRefreshMinIntervalMs = 30 * 1000;
constexpr std::size_t kMaxTokenBytes = 64 * 1024;

template <class T, void (*Free)(T*)>
struct Freer {
    void operator()(T* value) const { Free(value); }
};
using Bn = std::unique_ptr<BIGNUM, Freer<BIGNUM, BN_free>>;
using ParamBuilder = std::unique_ptr<OSSL_PARAM_BLD, Freer<OSSL_PARAM_BLD, OSSL_PARAM_BLD_free>>;
using Params = std::unique_ptr<OSSL_PARAM, Freer<OSSL_PARAM, OSSL_PARAM_free>>;
using PkeyCtx = std::unique_ptr<EVP_PKEY_CTX, Freer<EVP_PKEY_CTX, EVP_PKEY_CTX_free>>;
using MdCtx = std::unique_ptr<EVP_MD_CTX, Freer<EVP_MD_CTX, EVP_MD_CTX_free>>;

bool is_base64url(std::string_view text) {
    if (text.empty()) return false;
    for (const char c : text) {
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) return false;
    }
    return true;
}

std::optional<Json> decode_object(std::string_view part) {
    const auto raw = lapilli::crypto::base64url_decode(part);
    if (!raw) return std::nullopt;
    auto value = lapilli::json::try_parse(*raw);
    if (!value || !value->is_object()) return std::nullopt;
    return value;
}

std::optional<std::string> string_of(const Json& object, const char* key) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_string()) return std::nullopt;
    return found->get<std::string>();
}

std::optional<double> number_of(const Json& object, const char* key) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_number()) return std::nullopt;
    return found->get<double>();
}

Bn bignum_of(const Json& jwk, const char* key) {
    const auto text = string_of(jwk, key);
    const auto raw = text ? lapilli::crypto::base64url_decode(*text) : std::nullopt;
    if (!raw || raw->empty() || raw->size() > 2048) return nullptr;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
    return Bn(BN_bin2bn(reinterpret_cast<const unsigned char*>(raw->data()), static_cast<int>(raw->size()), nullptr));
}

bool verify_rs256(std::string_view signed_text, const std::string& signature, evp_pkey_st* key) {
    const MdCtx context(EVP_MD_CTX_new());
    if (!context) return false;
    if (EVP_DigestVerifyInit(context.get(), nullptr, EVP_sha256(), nullptr, key) != 1) return false;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
    return EVP_DigestVerify(context.get(), reinterpret_cast<const unsigned char*>(signature.data()), signature.size(),
                            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
                            reinterpret_cast<const unsigned char*>(signed_text.data()), signed_text.size()) == 1;
}

AccessJwtResult refused(const char* reason) { return {false, reason, std::nullopt}; }

std::int64_t epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

} // namespace

std::optional<AccessJwtConfig> parse_access_jwt_config(const Json& value) {
    if (!value.is_object()) return std::nullopt;
    const auto team = string_of(value, "teamDomain");
    const auto audience = string_of(value, "audience");
    if (!team || !audience || team->size() > 512 || audience->size() > 512) return std::nullopt;
    static const std::regex team_domain(R"(^[a-z0-9]([a-z0-9-]{0,61}[a-z0-9])?\.cloudflareaccess\.com$)");
    static const std::regex aud_tag("^[a-f0-9]{64}$");
    AccessJwtConfig config{.team_domain = lapilli::text::ascii_lower(lapilli::text::js_trim(*team)),
                           .audience = lapilli::text::ascii_lower(lapilli::text::js_trim(*audience))};
    if (!std::regex_match(config.team_domain, team_domain) || !std::regex_match(config.audience, aud_tag)) return std::nullopt;
    return config;
}

PublicKey public_key_from_jwk(const Json& jwk) {
    if (!jwk.is_object() || string_of(jwk, "kty") != std::optional<std::string>("RSA")) return nullptr;
    const Bn n = bignum_of(jwk, "n");
    const Bn e = bignum_of(jwk, "e");
    if (!n || !e) return nullptr;
    const ParamBuilder builder(OSSL_PARAM_BLD_new());
    if (!builder || OSSL_PARAM_BLD_push_BN(builder.get(), OSSL_PKEY_PARAM_RSA_N, n.get()) != 1 ||
        OSSL_PARAM_BLD_push_BN(builder.get(), OSSL_PKEY_PARAM_RSA_E, e.get()) != 1) {
        return nullptr;
    }
    const Params params(OSSL_PARAM_BLD_to_param(builder.get()));
    const PkeyCtx context(EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr));
    EVP_PKEY* key = nullptr;
    if (!params || !context || EVP_PKEY_fromdata_init(context.get()) != 1 ||
        EVP_PKEY_fromdata(context.get(), &key, EVP_PKEY_PUBLIC_KEY, params.get()) != 1) {
        return nullptr;
    }
    return PublicKey(key, EVP_PKEY_free);
}

std::optional<std::string> access_jwt_key_id(std::string_view token) {
    if (token.size() > kMaxTokenBytes) return std::nullopt;
    const auto header = decode_object(token.substr(0, token.find('.')));
    auto kid = header ? string_of(*header, "kid") : std::nullopt;
    return kid && !kid->empty() ? kid : std::nullopt;
}

AccessJwtResult verify_access_jwt(std::string_view token, const AccessJwtConfig& config, const PublicKey& key, std::int64_t now_sec) {
    if (token.size() > kMaxTokenBytes) return refused("malformed");
    const auto first = token.find('.');
    const auto second = first == std::string_view::npos ? first : token.find('.', first + 1);
    if (second == std::string_view::npos || token.find('.', second + 1) != std::string_view::npos) return refused("malformed");
    const std::string_view encoded_header = token.substr(0, first);
    const std::string_view encoded_claims = token.substr(first + 1, second - first - 1);
    const std::string_view encoded_signature = token.substr(second + 1);
    if (!is_base64url(encoded_header) || !is_base64url(encoded_claims) || !is_base64url(encoded_signature)) return refused("malformed");
    const auto header = decode_object(encoded_header);
    const auto claims = decode_object(encoded_claims);
    if (!header || !claims) return refused("malformed");
    if (string_of(*header, "alg") != std::optional<std::string>("RS256")) return refused("unsupported_alg");
    if (!key) return refused("unknown_key");
    const auto signature = lapilli::crypto::base64url_decode(encoded_signature);
    if (!signature || !verify_rs256(token.substr(0, second), *signature, key.get())) return refused("bad_signature");
    if (string_of(*claims, "iss") != std::optional<std::string>("https://" + config.team_domain)) return refused("bad_issuer");

    const auto aud = claims->find("aud");
    bool addressed = false;
    if (aud != claims->end()) {
        const auto matches = [&config](const Json& value) {
            return value.is_string() && lapilli::text::ascii_lower(value.get_ref<const std::string&>()) == config.audience;
        };
        if (aud->is_array()) {
            for (const auto& value : *aud) addressed = addressed || matches(value);
        } else {
            addressed = matches(*aud);
        }
    }
    if (!addressed) return refused("bad_audience");
    const auto now = static_cast<double>(now_sec);
    const auto expires = number_of(*claims, "exp");
    if (!expires || !(*expires + kClockSkewSec >= now)) return refused("expired");
    const auto not_before = number_of(*claims, "nbf");
    if (not_before && *not_before - kClockSkewSec > now) return refused("not_yet_valid");
    auto subject = string_of(*claims, "email");
    if (!subject) subject = string_of(*claims, "sub");
    return {true, {}, subject};
}

std::optional<std::string> fetch_certs(const std::string& url) {
    lapilli::http::ClientRequest request;
    request.url = url;
    request.redirect = lapilli::http::RedirectMode::error;
    request.connect_timeout = std::chrono::milliseconds(5000);
    request.timeout = std::chrono::milliseconds(5000);
    request.max_body = 1u << 20;
    request.user_agent = "excubitor";
    auto response = lapilli::http::try_fetch(request);
    if (!response || !response->ok()) return std::nullopt;
    return std::move(response->body);
}

AdminAccessVerifier::AdminAccessVerifier(AccessJwtConfig config, CertsFetch fetch, std::function<std::int64_t()> now_ms)
    : config_(std::move(config)), fetch_(std::move(fetch)), now_ms_(now_ms ? std::move(now_ms) : epoch_ms) {}

void AdminAccessVerifier::refresh() {
    attempted_at_ = now_ms_();
    const auto body = fetch_("https://" + config_.team_domain + "/cdn-cgi/access/certs");
    if (!body) return;  // keep the previous keys; unknown kids stay refused
    const auto document = lapilli::json::try_parse(*body);
    if (!document || !document->is_object()) return;
    const auto listed = document->find("keys");
    if (listed == document->end() || !listed->is_array()) return;
    std::map<std::string, PublicKey> next;
    for (const auto& jwk : *listed) {
        if (!jwk.is_object()) continue;
        const auto kid = string_of(jwk, "kid");
        if (!kid) continue;
        if (auto key = public_key_from_jwk(jwk)) next[*kid] = std::move(key);
    }
    if (next.empty()) return;
    keys_ = std::move(next);
    fetched_at_ = now_ms_();
}

PublicKey AdminAccessVerifier::key(const std::string& kid) {
    // The lock is held over the fetch: concurrent requests wait for the same refresh.
    std::lock_guard lock(mutex_);
    const std::int64_t now = now_ms_();
    const bool stale = now - fetched_at_ > kKeysTtlMs;
    if ((stale || !keys_.contains(kid)) && now - attempted_at_ >= kRefreshMinIntervalMs) refresh();
    const auto found = keys_.find(kid);
    return found == keys_.end() ? nullptr : found->second;
}

bool AdminAccessVerifier::verify(const std::string& token) { return check(token).ok; }

AccessJwtResult AdminAccessVerifier::check(const std::string& token) {
    const auto kid = access_jwt_key_id(token);
    if (!kid) return refused("malformed");
    return verify_access_jwt(token, config_, key(*kid), now_ms_() / 1000);
}

} // namespace excubitor::security
