// Domain: http-api
#pragma once

#include <lapilli/json.hpp>
#include <openssl/types.h>
#include <chrono>
#include <cstdint>
#include <variant>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace excubitor::backend {

// Offline equivalent of admin-access.ts. The resolver must select an already
// trusted key for this issuer and kid; the assertion never supplies a key or URL.
using AccessKey = std::shared_ptr<EVP_PKEY>;
using AccessKeys = std::function<AccessKey(std::string_view issuer, std::string_view kid)>;
// One cache per trusted issuer. Fetch is supplied by the caller, never by a
// request. There is deliberately no network or runtime-secret adapter here.
using AccessClock = std::function<std::chrono::steady_clock::time_point()>;
using AccessFetch = std::function<lapilli::Json()>;
[[nodiscard]] AccessKeys cached_access_keys(std::string issuer, AccessFetch fetch,
                                            AccessClock clock = std::chrono::steady_clock::now);

enum class AccessError { invalid_config, malformed, unsupported_alg, unknown_key, bad_signature,
                         bad_issuer, bad_audience, expired, not_yet_valid, unavailable };
struct AccessIdentity {
    std::optional<std::string> subject;
    enum class Source { none, email, sub };
    Source source = Source::none;
};
std::optional<std::string> access_issuer(const lapilli::Json& config);
using AccessResult = std::variant<AccessError, AccessIdentity>;
/** A compact RS256 JWT whose key `keys` gives for `issuer` and the token's kid: its claims, signature checked. iss, aud and the times are the caller's. */
[[nodiscard]] std::variant<AccessError, lapilli::Json> verified_claims(std::string_view token, std::string_view issuer, const AccessKeys& keys);
[[nodiscard]] AccessResult verify_access(
    std::string_view assertion, const lapilli::Json& config, const AccessKeys& keys, std::optional<std::int64_t> now_sec = std::nullopt);
} // namespace excubitor::backend
