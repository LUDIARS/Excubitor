// Domain: http-api
// The boundary of the management API (stage 5a-4): the browser allowlist, the Host / Origin /
// Sec-Fetch-Site decision and the Cloudflare Access JWT. Cases of src/security/*.test.ts.
#include "lapilli/test/check.hpp"

#include "security/browser_allowlist.hpp"
#include "security/cf_access_jwt.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/json.hpp>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include <memory>
#include <string>

namespace sec = excubitor::security;
using lapilli::Json;

namespace {

const std::string kPublic = "https://ex.example.com";
const std::string kSite = "http://100.84.227.24:17332";
constexpr std::int64_t kNow = 1'800'000'000;

std::string decide(const sec::BrowserRequest& request, const sec::BrowserAllowlist& allowlist = {}) {
    const auto decision = sec::evaluate_browser_request(request, allowlist);
    return decision.error ? *decision.error : decision.requires_access ? "access" : "ok";
}

struct Key {
    std::shared_ptr<EVP_PKEY> pkey{EVP_RSA_gen(2048), EVP_PKEY_free};

    std::string part(const char* name) const {
        BIGNUM* number = nullptr;
        EVP_PKEY_get_bn_param(pkey.get(), name, &number);
        std::string raw(static_cast<std::size_t>(BN_num_bytes(number)), '\0');
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
        BN_bn2bin(number, reinterpret_cast<unsigned char*>(raw.data()));
        BN_free(number);
        return lapilli::crypto::base64url_encode(raw);
    }
    Json jwk(const std::string& kid) const {
        return Json{{"kty", "RSA"}, {"n", part(OSSL_PKEY_PARAM_RSA_N)}, {"e", part(OSSL_PKEY_PARAM_RSA_E)}, {"kid", kid}};
    }
    std::string sign(const std::string& text) const {
        std::unique_ptr<EVP_MD_CTX, void (*)(EVP_MD_CTX*)> context(EVP_MD_CTX_new(), EVP_MD_CTX_free);
        EVP_DigestSignInit(context.get(), nullptr, EVP_sha256(), nullptr, pkey.get());
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
        const auto* data = reinterpret_cast<const unsigned char*>(text.data());
        std::size_t size = 0;
        EVP_DigestSign(context.get(), nullptr, &size, data, text.size());
        std::string out(size, '\0');
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
        EVP_DigestSign(context.get(), reinterpret_cast<unsigned char*>(out.data()), &size, data, text.size());
        out.resize(size);
        return out;
    }
};

const Key& team_key() {
    static const Key key;
    return key;
}

const sec::AccessJwtConfig kConfig{.team_domain = "team.cloudflareaccess.com", .audience = std::string(64, 'a')};

Json good_claims() {
    return Json{{"iss", "https://team.cloudflareaccess.com"}, {"aud", Json::array({kConfig.audience})}, {"exp", kNow + 300},
                {"nbf", kNow - 10},                           {"email", "admin@example.com"}};
}

std::string jwt(const Json& claims, const Key& key = team_key(), const Json& header = Json{{"alg", "RS256"}, {"kid", "k1"}}) {
    const std::string text = lapilli::crypto::base64url_encode(lapilli::json::stringify(header)) + "." +
                             lapilli::crypto::base64url_encode(lapilli::json::stringify(claims));
    return text + "." + lapilli::crypto::base64url_encode(key.sign(text));
}

Json with(Json object, const std::string& name, const Json& value) {
    object[name] = value;
    return object;
}

} // namespace

LAPILLI_TEST("browser boundary: only loopback hosts without an allowlist") {
    LAPILLI_CHECK_EQ(decide({"localhost", "http:", {}, {}}), std::string("ok"));
    LAPILLI_CHECK_EQ(decide({"127.0.0.1:17332", "http:", {}, {}}), std::string("ok"));
    LAPILLI_CHECK_EQ(decide({"[::1]:17332", "http:", "http://[::1]:17332", "same-origin"}), std::string("ok"));
    LAPILLI_CHECK_EQ(decide({"localhost:17332", "http:", "http://localhost:17332", {}}), std::string("ok"));
    LAPILLI_CHECK_EQ(decide({"localhost", "http:", "null", {}}), std::string("invalid_origin"));
    LAPILLI_CHECK_EQ(decide({"localhost", "http:", "https://attacker.invalid", {}}), std::string("invalid_origin"));
    LAPILLI_CHECK_EQ(decide({"localhost", "http:", {}, "cross-site"}), std::string("cross_site_request"));
    for (const char* host : {"attacker.invalid", "ex.example.com", "100.84.227.24:17332", "", "user@localhost", "localhost/x"}) {
        LAPILLI_CHECK_EQ(decide({host, "http:", {}, {}}), std::string("invalid_host"));
    }
}

LAPILLI_TEST("browser boundary: only the listed origins, each for its own host; public hosts need Access") {
    const auto allowlist = sec::parse_browser_allowlist(kPublic + ", " + kSite).allowlist;
    LAPILLI_CHECK_EQ(decide({"ex.example.com", "http:", kPublic, "same-origin"}, allowlist), std::string("access"));
    LAPILLI_CHECK_EQ(decide({"ex.example.com", "http:", {}, {}}, allowlist), std::string("access"));
    LAPILLI_CHECK_EQ(decide({"100.84.227.24:17332", "http:", kSite, "same-origin"}, allowlist), std::string("ok"));
    LAPILLI_CHECK_EQ(decide({"attacker.invalid", "http:", "https://attacker.invalid", {}}, allowlist), std::string("invalid_host"));
    LAPILLI_CHECK_EQ(decide({"ex.example.com", "http:", "https://attacker.invalid", {}}, allowlist), std::string("invalid_origin"));
    LAPILLI_CHECK_EQ(decide({"localhost", "http:", kPublic, {}}, allowlist), std::string("invalid_origin"));
    LAPILLI_CHECK_EQ(decide({"ex.example.com", "http:", kSite, {}}, allowlist), std::string("invalid_origin"));
    LAPILLI_CHECK_EQ(decide({"ex.example.com", "http:", kPublic, "cross-site"}, allowlist), std::string("cross_site_request"));
    LAPILLI_CHECK_EQ(decide({"localhost", "http:", "http://localhost", {}}, allowlist), std::string("ok"));
}

LAPILLI_TEST("browser allowlist: wildcard, path, credential and non-http entries are refused; public hosts can be dropped") {
    const auto bad = sec::parse_browser_allowlist(
        "https://*.example.com,https://ex.example.com/admin,https://u:p@ex.example.com,file:///x,not a url");
    LAPILLI_CHECK(bad.allowlist.origins.empty());
    LAPILLI_CHECK_EQ(bad.invalid.size(), std::size_t{5});
    const auto allowlist = sec::parse_browser_allowlist(kPublic + "," + kSite).allowlist;
    LAPILLI_CHECK_EQ(allowlist.access_hosts.size(), std::size_t{1});
    LAPILLI_CHECK(allowlist.access_hosts.contains("ex.example.com"));
    const auto reduced = sec::without_public_origins(allowlist);
    LAPILLI_CHECK_EQ(reduced.origins.size(), std::size_t{1});
    LAPILLI_CHECK(reduced.origins.contains(kSite));
    LAPILLI_CHECK(!reduced.hosts.contains("ex.example.com"));
}

LAPILLI_TEST("browser allowlist: private-network and public host names") {
    for (const char* name : {"localhost", "127.0.0.1", "10.1.2.3", "172.16.0.1", "192.168.1.5", "100.84.227.24", "169.254.1.1",
                             "[fd7a:115c:a1e0::1]", "[fe80::1]", "gromac.tail1234.ts.net"}) {
        LAPILLI_CHECK(sec::is_private_network_hostname(name));
    }
    for (const char* name : {"ex.example.com", "8.8.8.8", "172.32.0.1", "100.128.0.1", "[2001:db8::1]"}) {
        LAPILLI_CHECK(!sec::is_private_network_hostname(name));
    }
}

LAPILLI_TEST("Access JWT: a token of the team key for this AUD; forged, foreign and expired ones are refused") {
    const auto key = sec::public_key_from_jwk(team_key().jwk("k1"));
    const auto accepted = sec::verify_access_jwt(jwt(good_claims()), kConfig, key, kNow);
    LAPILLI_CHECK(accepted.ok);
    LAPILLI_CHECK_EQ(accepted.subject.value_or(""), std::string("admin@example.com"));
    LAPILLI_CHECK_EQ(sec::access_jwt_key_id(jwt(good_claims())).value_or(""), std::string("k1"));

    const auto reason = [&key](const std::string& token) { return sec::verify_access_jwt(token, kConfig, key, kNow).reason; };
    const Key other;
    LAPILLI_CHECK_EQ(reason(jwt(good_claims(), other)), std::string("bad_signature"));
    LAPILLI_CHECK_EQ(reason(jwt(with(good_claims(), "aud", Json::array({std::string(64, 'b')})))), std::string("bad_audience"));
    LAPILLI_CHECK_EQ(reason(jwt(with(good_claims(), "iss", "https://evil.cloudflareaccess.com"))), std::string("bad_issuer"));
    LAPILLI_CHECK_EQ(reason(jwt(with(good_claims(), "exp", kNow - 3600))), std::string("expired"));
    LAPILLI_CHECK_EQ(reason(jwt(with(good_claims(), "exp", nullptr))), std::string("expired"));
    LAPILLI_CHECK_EQ(reason(jwt(with(good_claims(), "nbf", kNow + 3600))), std::string("not_yet_valid"));
    LAPILLI_CHECK_EQ(reason(jwt(good_claims(), team_key(), Json{{"alg", "none"}, {"kid", "k1"}})), std::string("unsupported_alg"));
    LAPILLI_CHECK_EQ(reason("not-a-jwt"), std::string("malformed"));
    LAPILLI_CHECK_EQ(reason(jwt(good_claims()) + ".x"), std::string("malformed"));
    LAPILLI_CHECK_EQ(sec::verify_access_jwt(jwt(good_claims()), kConfig, nullptr, kNow).reason, std::string("unknown_key"));
}

LAPILLI_TEST("Access JWT: only a well-formed runtime-config entry") {
    const auto config =
        sec::parse_access_jwt_config(Json{{"teamDomain", "Team.cloudflareaccess.com"}, {"audience", std::string(64, 'A')}});
    LAPILLI_CHECK(config && config->team_domain == kConfig.team_domain && config->audience == kConfig.audience);
    LAPILLI_CHECK(!sec::parse_access_jwt_config(Json{{"teamDomain", "evil.example.com"}, {"audience", std::string(64, 'a')}}));
    LAPILLI_CHECK(!sec::parse_access_jwt_config(Json{{"teamDomain", kConfig.team_domain}, {"audience", "short"}}));
    LAPILLI_CHECK(!sec::parse_access_jwt_config(nullptr));
}

LAPILLI_TEST("Access JWT: the team certs are fetched once; an unknown kid waits for the refresh interval") {
    int fetches = 0;
    std::string url;
    std::int64_t now = kNow * 1000;
    sec::AdminAccessVerifier verifier(
        kConfig,
        [&](const std::string& target) -> std::optional<std::string> {
            ++fetches;
            url = target;
            return lapilli::json::stringify(Json{{"keys", Json::array({Json{{"kid", "bad"}, {"kty", "EC"}}, team_key().jwk("k1")})}});
        },
        [&now] { return now; });
    LAPILLI_CHECK(verifier.verify(jwt(good_claims())));
    LAPILLI_CHECK(verifier.verify(jwt(good_claims())));
    LAPILLI_CHECK_EQ(fetches, 1);
    LAPILLI_CHECK_EQ(url, std::string("https://team.cloudflareaccess.com/cdn-cgi/access/certs"));
    const std::string unknown = jwt(good_claims(), team_key(), Json{{"alg", "RS256"}, {"kid", "other"}});
    LAPILLI_CHECK(!verifier.verify(unknown));
    LAPILLI_CHECK_EQ(fetches, 1);
    now += 31'000;
    LAPILLI_CHECK(!verifier.verify(unknown));
    LAPILLI_CHECK_EQ(fetches, 2);
    LAPILLI_CHECK(!verifier.verify("garbage"));
}
