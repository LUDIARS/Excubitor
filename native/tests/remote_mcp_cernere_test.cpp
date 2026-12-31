// Domain: mcp-server
// The owner's login at Cernere for the consent page (spec/feature/remote-mcp-duet.md §17), against a fake Cernere:
// the right person, someone else, an expired or wrongly signed id_token, another browser, a reused state.
#include "remote_mcp/app.hpp"
#include "remote_mcp/cernere.hpp"
#include "remote_mcp/policy.hpp"
#include "support/test_support.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/test/check.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <openssl/bn.h>
#include <openssl/core_names.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>

#include <map>
#include <memory>

using namespace excubitor;
using namespace excubitor::remote_mcp;

namespace {

const std::string kSecret = "test-client-secret-0123456789abcdef";
const std::string kCrSecret = "cernere-secret-0123456789";
const std::string kIssuer = "https://cr.example.com";
const std::string kBack = "http://127.0.0.1:9";
const std::string kDuet = "https://claude.ai/api/mcp/auth_callback";

using Key = std::shared_ptr<EVP_PKEY>;

Key new_key() {
    EVP_PKEY* raw = EVP_RSA_gen(2048);
    return Key(raw, EVP_PKEY_free);
}

std::string number_of(EVP_PKEY* key, const char* name) {
    BIGNUM* value = nullptr;
    EVP_PKEY_get_bn_param(key, name, &value);
    std::string bytes(static_cast<std::size_t>(BN_num_bytes(value)), '\0');
    BN_bn2bin(value, reinterpret_cast<unsigned char*>(bytes.data()));
    BN_free(value);
    return lapilli::crypto::base64url_encode(bytes);
}

Json jwks_of(EVP_PKEY* key, const std::string& kid) {
    Json one = Json::object();
    one["kty"] = "RSA";
    one["kid"] = kid;
    one["use"] = "sig";
    one["alg"] = "RS256";
    one["n"] = number_of(key, OSSL_PKEY_PARAM_RSA_N);
    one["e"] = number_of(key, OSSL_PKEY_PARAM_RSA_E);
    Json out = Json::object();
    out["keys"] = Json::array({one});
    return out;
}

std::string signed_jwt(EVP_PKEY* key, const std::string& kid, const Json& claims) {
    Json header = Json::object();
    header["alg"] = "RS256";
    header["typ"] = "JWT";
    header["kid"] = kid;
    const std::string input = lapilli::crypto::base64url_encode(header.dump()) + "." + lapilli::crypto::base64url_encode(claims.dump());
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> ctx(EVP_MD_CTX_new(), EVP_MD_CTX_free);
    EVP_DigestSignInit(ctx.get(), nullptr, EVP_sha256(), nullptr, key);
    std::size_t size = 0;
    EVP_DigestSign(ctx.get(), nullptr, &size, reinterpret_cast<const unsigned char*>(input.data()), input.size());
    std::string signature(size, '\0');
    EVP_DigestSign(ctx.get(), reinterpret_cast<unsigned char*>(signature.data()), &size, reinterpret_cast<const unsigned char*>(input.data()), input.size());
    signature.resize(size);
    return input + "." + lapilli::crypto::base64url_encode(signature);
}

Json section(const std::string& extra = "") {
    return lapilli::json::parse(R"({"public_base_url":"https://mcp.example.com","client_id":"duet-claude-ai","identity":"cernere",
        "cernere":{"issuer":"https://cr.example.com","client_id":"excubitor-mcp","allowed_subjects":["user-km"],"backchannel_url":"http://127.0.0.1:9"})" +
                                extra + "}");
}

/** What the fake Cernere puts in the id_token, changed per case. */
struct Issue {
    std::string sub = "user-km";
    std::string iss = kIssuer;
    Json aud = "excubitor-mcp";
    long long exp_offset = 300;
    bool own_key = true;
    bool same_nonce = true;
    std::optional<std::string> email;
    bool email_verified = false;
};

class World {
public:
    explicit World(const Json& raw = section()) : key_(new_key()), other_(new_key()), store_(":memory:", 600, 3600, [this] { return now; }) {
        AppDeps deps;
        deps.config = parse_section(raw, test::FakeEnv());
        deps.config.client_secret = kSecret;
        deps.config.excubitor_url = "http://127.0.0.1:1";
        deps.config.cernere.client_secret = kCrSecret;
        deps.store = &store_;
        deps.identity = [](const std::optional<std::string>&) -> Identity { throw std::runtime_error("Access must not be asked with identity cernere"); };
        deps.audit = [this](const Json& event) { audits.push_back(event); };
        deps.now_ms = [this] { return now; };
        deps.fetch = [](const lapilli::http::ClientRequest&) { return lapilli::http::ClientResponse{}; };
        deps.cernere = std::make_shared<const CernereLogin>(deps.config, [this](const lapilli::http::ClientRequest& request) { return as_cernere(request); },
                                                            [this] { return now; });
        app_ = std::make_unique<App>(std::move(deps));
    }

    long long now = 1'767'225'600'000;
    Issue issue;
    std::vector<Json> audits;
    std::vector<std::string> cernere_calls;

    Response ask(const std::string& method, const std::string& target, const std::map<std::string, std::string>& headers = {}, const std::string& body = "") {
        Request request;
        request.method = method;
        request.target = target;
        const std::size_t mark = target.find('?');
        request.path = target.substr(0, mark);
        request.query = mark == std::string::npos ? "" : target.substr(mark + 1);
        for (const auto& [name, value] : headers) request.headers.emplace_back(name, value);
        request.body = body;
        return app_->answer(request);
    }

    /** Duet opens the authorize page: where the browser is sent, and the cookie it gets. */
    struct Sent {
        lapilli::url::QueryList query;
        std::string cookie;
        int status = 0;
    };
    Sent start(const std::map<std::string, std::string>& headers = {}) {
        const std::string challenge = lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw("duet-verifier-0123456789012345678901234567890"));
        const auto answer = ask("GET", "/oauth/authorize?" + lapilli::url::serialize_query({{"response_type", "code"},
                                                                                           {"client_id", "duet-claude-ai"},
                                                                                           {"redirect_uri", kDuet},
                                                                                           {"state", "duet-state"},
                                                                                           {"code_challenge", challenge},
                                                                                           {"code_challenge_method", "S256"},
                                                                                           {"scope", "excubitor.read"}}),
                                headers);
        Sent out;
        out.status = answer.status;
        for (const auto& [name, value] : answer.headers) {
            if (name == "location") {
                const auto url = lapilli::url::parse(value);
                LAPILLI_CHECK(value.starts_with(kIssuer + "/oidc/authorize?"));
                out.query = lapilli::url::parse_query(url->search);
            }
            if (name == "set-cookie") out.cookie = value.substr(0, value.find(';'));
        }
        return out;
    }

    /** Cernere sends the browser back with a code. */
    Response come_back(const Sent& sent, const std::string& cookie) {
        nonce_ = lapilli::url::query_get(sent.query, "nonce").value_or("");
        challenge_ = lapilli::url::query_get(sent.query, "code_challenge").value_or("");
        std::map<std::string, std::string> headers;
        if (!cookie.empty()) headers["cookie"] = "other=1; " + cookie;
        return ask("GET", std::string(kCernereCallbackPath) + "?" +
                              lapilli::url::serialize_query({{"code", "cr-code-1"}, {"state", lapilli::url::query_get(sent.query, "state").value_or("")}}),
                   headers);
    }

    static std::string request_id_of(const Response& page) {
        const std::string mark = "name=\"request_id\" value=\"";
        const auto at = page.body.find(mark);
        if (at == std::string::npos) return "";
        return page.body.substr(at + mark.size(), page.body.find('"', at + mark.size()) - at - mark.size());
    }

    bool keys_asked() const {
        return std::find(cernere_calls.begin(), cernere_calls.end(), "GET " + kBack + "/.well-known/jwks.json") != cernere_calls.end();
    }

private:
    Key key_;
    Key other_;
    TokenStore store_;
    std::unique_ptr<App> app_;
    std::string nonce_;
    std::string challenge_;

    lapilli::http::ClientResponse as_cernere(const lapilli::http::ClientRequest& request) {
        cernere_calls.push_back(request.method + " " + request.url);
        lapilli::http::ClientResponse out;
        if (request.method == "GET" && request.url == kBack + "/.well-known/jwks.json") {
            out.status = 200;
            out.body = jwks_of(key_.get(), "k1").dump();
            return out;
        }
        if (request.method == "POST" && request.url == kBack + "/oidc/token") {
            const auto auth = lapilli::http::header_value(request.headers, "authorization").value_or("");
            const auto form = lapilli::url::parse_query("?" + request.body);
            const std::string verifier = lapilli::url::query_get(form, "code_verifier").value_or("");
            const bool good = auth == "Basic " + lapilli::crypto::base64_encode("excubitor-mcp:" + kCrSecret) &&
                              lapilli::url::query_get(form, "code") == "cr-code-1" &&
                              lapilli::url::query_get(form, "redirect_uri") == "https://mcp.example.com/oauth/cernere/callback" &&
                              lapilli::crypto::base64url_encode(lapilli::crypto::sha256_raw(verifier)) == challenge_;
            if (!good) {
                out.status = 400;
                out.body = R"({"error":"invalid_grant"})";
                return out;
            }
            Json claims = Json::object();
            claims["iss"] = issue.iss;
            claims["aud"] = issue.aud;
            claims["sub"] = issue.sub;
            claims["iat"] = now / 1000;
            claims["exp"] = now / 1000 + issue.exp_offset;
            claims["nonce"] = issue.same_nonce ? nonce_ : "another-nonce";
            claims["amr"] = Json::array({"passkey"});
            if (issue.email) {
                claims["email"] = *issue.email;
                claims["email_verified"] = issue.email_verified;
            }
            Json body = Json::object();
            body["access_token"] = "cr-at";
            body["token_type"] = "Bearer";
            body["id_token"] = signed_jwt(issue.own_key ? key_.get() : other_.get(), "k1", claims);
            out.status = 200;
            out.body = body.dump();
            return out;
        }
        out.status = 404;
        return out;
    }
};

std::string last_reason(const World& world) {
    for (auto it = world.audits.rbegin(); it != world.audits.rend(); ++it) {
        if (it->contains("reason")) return (*it)["reason"].get<std::string>();
    }
    return "";
}

} // namespace

LAPILLI_TEST("cernere: the owner logs in at Cernere, answers the consent page, and Duet gets its code") {
    World world;
    const auto sent = world.start({{"cf-access-jwt-assertion", "whatever"}});
    LAPILLI_CHECK_EQ(sent.status, 302);
    LAPILLI_CHECK_EQ(lapilli::url::query_get(sent.query, "client_id").value_or(""), std::string("excubitor-mcp"));
    LAPILLI_CHECK_EQ(lapilli::url::query_get(sent.query, "redirect_uri").value_or(""), std::string("https://mcp.example.com/oauth/cernere/callback"));
    LAPILLI_CHECK_EQ(lapilli::url::query_get(sent.query, "code_challenge_method").value_or(""), std::string("S256"));
    LAPILLI_CHECK(sent.cookie.starts_with(std::string(kCernereCookie) + "=brw_"));
    const auto page = world.come_back(sent, sent.cookie);
    LAPILLI_CHECK_EQ(page.status, 200);
    LAPILLI_CHECK(page.body.find("cr:user-km") != std::string::npos);
    const std::string id = World::request_id_of(page);
    LAPILLI_CHECK(!id.empty());
    // The answer without the browser's cookie is nobody's, and spends the page.
    const auto stranger = world.ask("POST", "/oauth/authorize", {{"content-type", "application/x-www-form-urlencoded"}}, "request_id=" + id + "&decision=approve");
    LAPILLI_CHECK_EQ(stranger.status, 403);
    LAPILLI_CHECK_EQ(last_reason(world), std::string("browser_mismatch"));

    const auto again = world.start();
    const auto shown = world.come_back(again, again.cookie);
    const auto approved = world.ask("POST", "/oauth/authorize", {{"content-type", "application/x-www-form-urlencoded"}, {"cookie", again.cookie}},
                                    "request_id=" + World::request_id_of(shown) + "&decision=approve");
    LAPILLI_CHECK_EQ(approved.status, 302);
    std::string location;
    bool cleared = false;
    for (const auto& [name, value] : approved.headers) {
        if (name == "location") location = value;
        if (name == "set-cookie" && value.find("Max-Age=0") != std::string::npos) cleared = true;
    }
    LAPILLI_CHECK(location.starts_with(kDuet + "?") && location.find("code=") != std::string::npos && location.find("state=duet-state") != std::string::npos);
    LAPILLI_CHECK(cleared);
    LAPILLI_CHECK(world.keys_asked());
}

LAPILLI_TEST("cernere: someone else is refused and shown their own id, an expired or wrongly signed id_token is nobody") {
    const auto refused = [](const std::function<void(Issue&)>& change, const std::string& reason, int status = 403) {
        World world;
        change(world.issue);
        const auto sent = world.start();
        const auto page = world.come_back(sent, sent.cookie);
        LAPILLI_CHECK_EQ(page.status, status);
        LAPILLI_CHECK_EQ(last_reason(world), reason);
        LAPILLI_CHECK(World::request_id_of(page).empty());
        return page;
    };
    const auto other = refused([](Issue& issue) { issue.sub = "user-other"; }, "subject_not_allowed");
    LAPILLI_CHECK(other.body.find("user-other") != std::string::npos);
    refused([](Issue& issue) { issue.exp_offset = -120; }, "id_token_expired");
    refused([](Issue& issue) { issue.own_key = false; }, "id_token_bad_signature");
    refused([](Issue& issue) { issue.same_nonce = false; }, "id_token_bad_nonce");
    refused([](Issue& issue) { issue.aud = "someone-else"; }, "id_token_bad_audience");
    refused([](Issue& issue) { issue.aud = Json::array({"excubitor-mcp", "someone-else"}); }, "id_token_bad_audience");
    refused([](Issue& issue) { issue.iss = "https://cr.evil.example"; }, "id_token_bad_issuer");
    // A mail counts only when Cernere says it is verified, and only when the config lists it.
    refused([](Issue& issue) { issue.sub = "user-other"; issue.email = "owner@example.com"; }, "subject_not_allowed");
}

LAPILLI_TEST("cernere: a verified mail on the allow list is enough without the sub") {
    World world(section(R"(,"allowed_emails":["owner@example.com"])"));
    world.issue.sub = "user-unknown";
    world.issue.email = "Owner@Example.com";
    world.issue.email_verified = true;
    const auto sent = world.start();
    const auto page = world.come_back(sent, sent.cookie);
    LAPILLI_CHECK_EQ(page.status, 200);
    LAPILLI_CHECK(page.body.find("owner@example.com") != std::string::npos);
}

LAPILLI_TEST("cernere: the way back must come from the same browser, once") {
    World world;
    const auto sent = world.start();
    const auto none = world.come_back(sent, "");
    LAPILLI_CHECK_EQ(none.status, 400);
    LAPILLI_CHECK_EQ(last_reason(world), std::string("browser_mismatch"));
    // That state is spent: the right browser cannot use it after a wrong one tried.
    const auto late = world.come_back(sent, sent.cookie);
    LAPILLI_CHECK_EQ(late.status, 400);
    LAPILLI_CHECK_EQ(last_reason(world), std::string("state_unknown"));

    const auto second = world.start();
    const auto wrong = world.come_back(second, std::string(kCernereCookie) + "=brw_someone_else");
    LAPILLI_CHECK_EQ(wrong.status, 400);
    LAPILLI_CHECK(world.cernere_calls.empty());

    const auto third = world.start();
    world.now += 11 * 60'000;
    const auto stale = world.come_back(third, third.cookie);
    LAPILLI_CHECK_EQ(stale.status, 400);
    LAPILLI_CHECK_EQ(last_reason(world), std::string("state_unknown"));
}

LAPILLI_TEST("cernere: a login that did not finish at Cernere goes back to Duet as access_denied") {
    World world;
    const auto sent = world.start();
    const auto answer = world.ask("GET", std::string(kCernereCallbackPath) + "?error=access_denied&state=" +
                                             lapilli::url::query_get(sent.query, "state").value_or(""),
                                  {{"cookie", sent.cookie}});
    LAPILLI_CHECK_EQ(answer.status, 302);
    bool to_duet = false;
    for (const auto& [name, value] : answer.headers) {
        if (name == "location") to_duet = value.starts_with(kDuet + "?") && value.find("error=access_denied") != std::string::npos;
    }
    LAPILLI_CHECK(to_duet);
}

LAPILLI_TEST("cernere: the config refuses an incomplete or unsafe section") {
    const auto refuses = [](const std::string& raw) {
        bool threw = false;
        try {
            (void)parse_section(lapilli::json::parse(raw), test::FakeEnv());
        } catch (const std::runtime_error&) {
            threw = true;
        }
        LAPILLI_CHECK(threw);
    };
    const std::string head = R"({"public_base_url":"https://mcp.example.com","client_id":"duet-claude-ai","identity":"cernere")";
    refuses(head + "}");
    refuses(head + R"(,"cernere":{"issuer":"http://cr.example.com","client_id":"x","allowed_subjects":["a"]}})");
    refuses(head + R"(,"cernere":{"issuer":"https://cr.example.com/","client_id":"x","allowed_subjects":["a"]}})");
    refuses(head + R"(,"cernere":{"issuer":"https://cr.example.com","client_id":"x","allowed_subjects":[]}})");
    refuses(head + R"(,"cernere":{"issuer":"https://cr.example.com","client_id":"x","allowed_subjects":["a"],"backchannel_url":"http://10.0.0.5:8080"}})");
    // Neither Access nor allowed emails are needed with Cernere.
    const Config ok = parse_section(section(), test::FakeEnv());
    LAPILLI_CHECK(ok.identity == IdentitySource::cernere);
    LAPILLI_CHECK(ok.access_team_domain.empty());
    LAPILLI_CHECK_EQ(ok.cernere.backchannel_url.value_or(""), kBack);
    // The secret comes from the environment only.
    test::FakeEnv env({{"EXCUBITOR_REMOTE_MCP_CLIENT_SECRET", kSecret}, {"EXCUBITOR_REMOTE_MCP_PORT", "17337"}, {"EXCUBITOR_URL", "http://127.0.0.1:17332"}});
    bool threw = false;
    try {
        (void)load_config(section(), env);
    } catch (const std::runtime_error& error) {
        threw = std::string(error.what()).find("EXCUBITOR_REMOTE_MCP_CERNERE_CLIENT_SECRET") != std::string::npos;
    }
    LAPILLI_CHECK(threw);
    env.set("EXCUBITOR_REMOTE_MCP_CERNERE_CLIENT_SECRET", kCrSecret);
    LAPILLI_CHECK_EQ(load_config(section(), env).cernere.client_secret, kCrSecret);
}
