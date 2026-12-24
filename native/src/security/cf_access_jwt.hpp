// Domain: http-api
// Cloudflare Access JWT (`Cf-Access-Jwt-Assertion`) verification (src/security/cf-access-jwt.ts and
// admin-access.ts). RS256 only; the key comes from https://<team>/cdn-cgi/access/certs by kid;
// iss, aud and the exp / nbf window (60 s skew) are checked. The keys are kept for one hour, an
// unknown kid refetches at most every 30 s, and a failed fetch means no key, so the token is refused.
#pragma once

#include <lapilli/json.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

struct evp_pkey_st;

namespace excubitor::security {

struct AccessJwtConfig {
    /** `<team>.cloudflareaccess.com` */
    std::string team_domain;
    /** The Access application's AUD tag (64 hex digits). */
    std::string audience;
};

/** parseAccessJwtConfig(value): the runtime-config `cloudflareAccess` entry, or nullopt when malformed. */
std::optional<AccessJwtConfig> parse_access_jwt_config(const lapilli::Json& value);

using PublicKey = std::shared_ptr<evp_pkey_st>;

/** createPublicKey({ key: jwk, format: 'jwk' }) for an RSA key; null when malformed. */
PublicKey public_key_from_jwk(const lapilli::Json& jwk);

struct AccessJwtResult {
    bool ok = false;
    /** malformed / unsupported_alg / unknown_key / bad_signature / bad_issuer / bad_audience / expired / not_yet_valid */
    std::string reason;
    /** The email claim, else sub. */
    std::optional<std::string> subject;
};

/** The kid of the token's header (to look the key up; nothing is verified). */
std::optional<std::string> access_jwt_key_id(std::string_view token);

AccessJwtResult verify_access_jwt(std::string_view token, const AccessJwtConfig& config, const PublicKey& key, std::int64_t now_sec);

/** GET <url>: the body of a 2xx answer, or nullopt (5 s deadline, redirects refused). */
using CertsFetch = std::function<std::optional<std::string>(const std::string& url)>;
std::optional<std::string> fetch_certs(const std::string& url);

/**
 * createAccessKeySource + createAdminAccessVerifier. Thread safe.
 * Thread-safety: thread-safe. Reentrancy: fetch and now_ms are called with the lock held and must not call back.
 */
class AdminAccessVerifier {
public:
    explicit AdminAccessVerifier(AccessJwtConfig config, CertsFetch fetch = fetch_certs,
                                 std::function<std::int64_t()> now_ms = nullptr);

    [[nodiscard]] bool verify(const std::string& token);
    /** verify() with the reason or the subject. */
    [[nodiscard]] AccessJwtResult check(const std::string& token);

private:
    PublicKey key(const std::string& kid);
    void refresh();

    AccessJwtConfig config_;
    CertsFetch fetch_;
    std::function<std::int64_t()> now_ms_;
    std::mutex mutex_;
    std::map<std::string, PublicKey> keys_;
    std::int64_t fetched_at_ = 0;
    std::int64_t attempted_at_ = 0;
};

} // namespace excubitor::security
