// Domain: http-api
#include "backend/access_jwt.hpp"
#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/core_names.h>
#include <openssl/param_build.h>
#include <map>
#include <mutex>
#include <algorithm>

namespace excubitor::backend {
namespace {
using lapilli::Json;

std::optional<std::string> field(const Json& object, const char* name) {
    const auto it = object.find(name);
    if (it == object.end() || !it->is_string()) return std::nullopt;
    return it->get<std::string>();
}

std::string ascii_lower(std::string value) {
    for (char& c : value) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
    return value;
}

bool valid_team(std::string_view team) {
    constexpr std::string_view suffix = ".cloudflareaccess.com";
    if (!team.ends_with(suffix)) return false;
    team.remove_suffix(suffix.size());
    return !team.empty() && team.size() <= 63 && team.front() != '-' && team.back() != '-' &&
           team.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-") == std::string_view::npos;
}

std::optional<Json> decode(std::string_view part) {
    auto data = lapilli::crypto::base64url_decode(part);
    if (!data) return std::nullopt;
    return lapilli::json::try_parse(*data, {65536, 4096, 32});
}

bool valid_signature(EVP_PKEY* key, std::string_view input, std::string_view signature) {
    if (!EVP_PKEY_is_a(key, "RSA") || EVP_PKEY_get_bits(key) < 2048) return false;
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    EVP_PKEY_CTX* params = nullptr;
    if (!ctx || EVP_DigestVerifyInit(ctx.get(), &params, EVP_sha256(), nullptr, key) != 1 ||
        EVP_PKEY_CTX_set_rsa_padding(params, RSA_PKCS1_PADDING) <= 0) return false;
    return EVP_DigestVerify(ctx.get(), reinterpret_cast<const unsigned char*>(signature.data()), signature.size(),
                            reinterpret_cast<const unsigned char*>(input.data()), input.size()) == 1;
}
} // namespace

namespace {
using KeyMap = std::map<std::string, AccessKey, std::less<>>;

AccessKey public_key(const Json& jwk) {
    if (field(jwk, "kty") != "RSA" || (jwk.contains("use") && field(jwk,"use") != "sig") ||
        (jwk.contains("alg") && field(jwk,"alg") != "RS256")) return {};
    auto n = lapilli::crypto::base64url_decode(field(jwk,"n").value_or(""));
    auto e = lapilli::crypto::base64url_decode(field(jwk,"e").value_or(""));
    if (!n || n->size() < 256 || n->size() > 1024 || !e || e->empty() || e->size() > 8) return {};
    auto number = [](const std::string& bytes) {
        return std::unique_ptr<BIGNUM, decltype(&BN_free)>(
            BN_bin2bn(reinterpret_cast<const unsigned char*>(bytes.data()), static_cast<int>(bytes.size()), nullptr),
            BN_free);
    };
    auto modulus = number(*n);
    auto exponent = number(*e);
    std::unique_ptr<OSSL_PARAM_BLD, decltype(&OSSL_PARAM_BLD_free)> builder(OSSL_PARAM_BLD_new(), OSSL_PARAM_BLD_free);
    if (!modulus || !exponent || !builder ||
        !OSSL_PARAM_BLD_push_BN(builder.get(), OSSL_PKEY_PARAM_RSA_N, modulus.get()) ||
        !OSSL_PARAM_BLD_push_BN(builder.get(), OSSL_PKEY_PARAM_RSA_E, exponent.get())) return {};
    std::unique_ptr<OSSL_PARAM, decltype(&OSSL_PARAM_free)> params(OSSL_PARAM_BLD_to_param(builder.get()), OSSL_PARAM_free);
    using Context = std::unique_ptr<EVP_PKEY_CTX, decltype(&EVP_PKEY_CTX_free)>;
    Context ctx(EVP_PKEY_CTX_new_from_name(nullptr, "RSA", nullptr), EVP_PKEY_CTX_free);
    EVP_PKEY* raw = nullptr;
    if (!ctx || !params || EVP_PKEY_fromdata_init(ctx.get()) != 1 ||
        EVP_PKEY_fromdata(ctx.get(), &raw, EVP_PKEY_PUBLIC_KEY, params.get()) != 1) return {};
    AccessKey key(raw, EVP_PKEY_free);
    Context check(EVP_PKEY_CTX_new_from_pkey(nullptr, raw, nullptr), EVP_PKEY_CTX_free);
    if (!check || EVP_PKEY_public_check(check.get()) != 1 || EVP_PKEY_get_bits(raw) < 2048) return {};
    return key;
}

KeyMap parse_keys(const Json& document) {
    KeyMap result;
    const auto entries = document.find("keys");
    if (entries == document.end() || !entries->is_array() || entries->size() > 128) return {};
    for (const auto& item : *entries) {
        auto kid = field(item, "kid");
        if (!kid || kid->empty()) continue;
        if (auto key = public_key(item); key && !result.emplace(*kid, std::move(key)).second) return {};
    }
    return result;
}

struct KeyCache {
    std::mutex mutex;
    KeyMap keys;
    std::optional<std::chrono::steady_clock::time_point> fetched, attempted;
};
} // namespace

AccessKeys cached_access_keys(std::string issuer, AccessFetch fetch, AccessClock clock) {
    return [issuer = std::move(issuer), fetch = std::move(fetch), clock = std::move(clock),
            cache = std::make_shared<KeyCache>()](std::string_view team, std::string_view kid) -> AccessKey {
        using namespace std::chrono_literals;
        if (issuer != team || kid.empty() || !fetch || !clock) return {};
        // Serialize refresh. The trusted loader must enforce its own deadline.
        std::lock_guard lock(cache->mutex);
        const auto current = clock();
        if (cache->attempted && current < *cache->attempted) return {};
        if (cache->fetched && current - *cache->fetched >= 1h) {
            cache->keys.clear();
            cache->fetched.reset();
        }
        if (auto it = cache->keys.find(kid); it != cache->keys.end()) return it->second;
        if (cache->attempted && current - *cache->attempted < 30s) return {};
        cache->attempted = current;
        auto next = parse_keys(fetch());
        if (next.empty()) return {};
        cache->keys.swap(next);
        cache->fetched = current;
        auto it = cache->keys.find(kid);
        return it != cache->keys.end() ? it->second : AccessKey{};
    };
}

std::optional<std::string> access_issuer(const Json& config) {
    const auto team = ascii_lower(lapilli::text::js_trim(field(config, "teamDomain").value_or("")));
    const auto aud = ascii_lower(lapilli::text::js_trim(field(config, "audience").value_or("")));
    if (!valid_team(team) || aud.size() != 64 || aud.find_first_not_of("0123456789abcdef") != std::string::npos)
        return std::nullopt;
    return "https://" + team;
}

AccessResult verify_access(
    std::string_view assertion, const Json& config, const AccessKeys& keys, std::optional<std::int64_t> now_sec) try {
    using enum AccessError;
    const auto issuer = access_issuer(config);
    if (!issuer) return invalid_config;
    const auto aud = ascii_lower(lapilli::text::js_trim(field(config, "audience").value_or("")));
    if (now_sec && *now_sec < 0) return unavailable;
    auto checked = verified_claims(assertion, *issuer, keys);
    if (const auto* error = std::get_if<AccessError>(&checked)) return *error;
    const auto claims = std::get<Json>(std::move(checked));
    if (field(claims, "iss") != *issuer) return bad_issuer;
    const auto audience = claims.find("aud");
    const auto matches = [&](const Json& v) { return v.is_string() && ascii_lower(v.get<std::string>()) == aud; };
    if (audience == claims.end() || !(audience->is_array() ? std::any_of(audience->begin(), audience->end(), matches)
                                                           : matches(*audience))) return bad_audience;
    constexpr double skew = 60;
    // Like createAdminAccessVerifier, sample wall time after resolving the key.
    const auto reference = now_sec.value_or(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
    if (reference < 0) return unavailable;
    const auto now = static_cast<double>(reference);
    const auto exp = claims.find("exp");
    if (exp == claims.end() || !exp->is_number() || exp->get<double>() + skew < now)
        return expired;
    const auto nbf = claims.find("nbf");
    if (nbf != claims.end() && (!nbf->is_number() || nbf->get<double>() - skew > now))
        return not_yet_valid;
    auto subject = field(claims, "email");
    if (subject) return AccessIdentity{std::move(subject),AccessIdentity::Source::email};
    subject = field(claims, "sub");
    // Preserve legacy verification but never use a malformed email as
    // authority to switch to a subject-only grant.
    return AccessIdentity{std::move(subject),claims.contains("email") ?
                          AccessIdentity::Source::none : AccessIdentity::Source::sub};
} catch (...) {
    // No parser, provider or resolver details in public errors.
    return AccessError::unavailable;
}
std::variant<AccessError, Json> verified_claims(std::string_view assertion, std::string_view issuer, const AccessKeys& keys) try {
    using enum AccessError;
    if (assertion.empty() || assertion.size() > 65536) return malformed;
    const auto first = assertion.find('.');
    const auto last = assertion.rfind('.');
    if (first == last || first == 0 || last == first + 1 || last + 1 == assertion.size() ||
        assertion.find('.', first + 1) != last) return malformed;
    const auto header = decode(assertion.substr(0, first));
    const auto signature = lapilli::crypto::base64url_decode(assertion.substr(last + 1));
    if (!header || !header->is_object() || !signature) return malformed;
    if (field(*header, "alg") != "RS256" || header->contains("crit") || header->contains("b64"))
        return unsupported_alg;
    const auto kid = field(*header, "kid");
    if (!keys || !kid || kid->empty() || kid->find('\0') != std::string::npos) return unknown_key;
    auto key = keys(issuer, *kid);
    if (!key) return unknown_key;
    if (!valid_signature(key.get(), assertion.substr(0, last), *signature)) return bad_signature;
    auto claims = decode(assertion.substr(first + 1, last - first - 1));
    if (!claims || !claims->is_object()) return malformed;
    return std::move(*claims);
} catch (...) {
    return AccessError::unavailable;
}
} // namespace excubitor::backend
