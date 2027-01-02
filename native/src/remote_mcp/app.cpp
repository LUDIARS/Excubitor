// Domain: mcp-server
#include "remote_mcp/app.hpp"

#include "backend/access_jwt.hpp"
#include "remote_mcp/policy.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/http/client.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <memory>
#include <stdexcept>
#include <utility>

namespace excubitor::remote_mcp {
namespace {

using LocalRequest = Request;
using LocalResponse = Response;
using lapilli::url::QueryList;

constexpr const char* kAuthorizePath = "/oauth/authorize";
constexpr const char* kResourcePath = "/.well-known/oauth-protected-resource";
constexpr const char* kServerPath = "/.well-known/oauth-authorization-server";
constexpr const char* kAccessHeader = "cf-access-jwt-assertion";
constexpr std::size_t kMostBody = 1024 * 1024;
constexpr long long kConsentTtlMs = 10 * 60'000;

std::string escaped(const std::string& text) {
    std::string out;
    for (const char c : text) {
        if (c == '&') out += "&amp;";
        else if (c == '<') out += "&lt;";
        else if (c == '>') out += "&gt;";
        else if (c == '"') out += "&quot;";
        else if (c == '\'') out += "&#39;";
        else out += c;
    }
    return out;
}

std::string page(const std::string& title, const std::string& body) {
    return "<!DOCTYPE html><html lang=\"ja\"><head><meta charset=\"utf-8\"><title>" + title + "</title>\n"
           "<style>body{font-family:system-ui,sans-serif;max-width:32rem;margin:3rem auto;padding:0 1rem;line-height:1.6}\n"
           "code{background:#f3f3f3;padding:0 .25rem}button{font-size:1rem;padding:.5rem 1.25rem;margin-right:.75rem}</style></head><body>" + body + "</body></html>";
}

/** Not to be framed, kept or fed from elsewhere. */
LocalResponse html(int status, const std::string& body) {
    LocalResponse out;
    out.status = status;
    out.content_type = "text/html; charset=utf-8";
    out.body = body;
    out.headers = {{"cache-control", "no-store"},
                   {"x-frame-options", "DENY"},
                   {"content-security-policy", "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; frame-ancestors 'none'"},
                   {"referrer-policy", "no-referrer"}};
    return out;
}

LocalResponse error_page(int status, const std::string& message) { return html(status, page("Excubitor", "<h1>許可できません</h1><p>" + escaped(message) + "</p>")); }

std::string consent_page(const std::string& id, const std::string& email, const AuthorizeRequest& request) {
    std::string scopes;
    for (const std::string& scope : request.scopes) scopes += "<li><code>" + escaped(scope) + "</code></li>";
    return page("Excubitor へのアクセス許可",
                "\n<h1>Excubitor へのアクセス許可</h1>\n<p><strong>" + escaped(email) + "</strong> としてログインしています。</p>\n"
                "<p>次の接続先に、Excubitor の操作を許可しますか。</p>\n<p><code>" + escaped(request.redirect_uri) + "</code></p>\n<ul>" + scopes + "</ul>\n"
                "<form method=\"post\" action=\"" + kAuthorizePath + "\">\n<input type=\"hidden\" name=\"request_id\" value=\"" + escaped(id) + "\">\n"
                "<button type=\"submit\" name=\"decision\" value=\"approve\">許可する</button>\n"
                "<button type=\"submit\" name=\"decision\" value=\"deny\">拒否する</button>\n</form>");
}

/** URLSearchParams#set */
void set_query(QueryList& query, const std::string& name, const std::string& value) {
    const auto found = std::find_if(query.begin(), query.end(), [&name](const auto& one) { return one.first == name; });
    if (found == query.end()) {
        query.emplace_back(name, value);
        return;
    }
    found->second = value;
    query.erase(std::remove_if(found + 1, query.end(), [&name](const auto& one) { return one.first == name; }), query.end());
}

LocalResponse redirect(const std::string& uri, const QueryList& more) {
    auto url = lapilli::url::parse(uri);
    if (!url) throw std::runtime_error("redirect_uri is no URL");
    QueryList query = lapilli::url::parse_query(url->search);
    for (const auto& [name, value] : more) set_query(query, name, value);
    url->search = "?" + lapilli::url::serialize_query(query);
    LocalResponse out;
    out.status = 302;
    out.content_type = "text/plain; charset=UTF-8";
    out.headers = {{"location", url->href()}, {"cache-control", "no-store"}, {"referrer-policy", "no-referrer"}};
    return out;
}

LocalResponse error_redirect(const std::string& uri, const std::optional<std::string>& state, const std::string& error, const std::string& description) {
    QueryList more = {{"error", error}, {"error_description", description}};
    if (state) more.emplace_back("state", *state);
    return redirect(uri, more);
}

/** The scopes as JSON. */
Json list_of(const std::vector<std::string>& words) { return Json(words); }

Json resource_metadata(const Config& config) {
    Json out = Json::object();
    out["resource"] = config.resource();
    out["authorization_servers"] = list_of({config.public_base_url});
    out["scopes_supported"] = list_of(all_scopes());
    out["bearer_methods_supported"] = list_of({"header"});
    out["resource_name"] = "Excubitor (LUDIARS service supervisor)";
    return out;
}

Json server_metadata(const Config& config) {
    const std::string& base = config.public_base_url;
    const Json ways = list_of({"client_secret_basic", "client_secret_post"});
    Json out = Json::object();
    out["issuer"] = base;
    out["authorization_endpoint"] = base + kAuthorizePath;
    out["token_endpoint"] = base + "/oauth/token";
    out["revocation_endpoint"] = base + "/oauth/revoke";
    out["response_types_supported"] = list_of({"code"});
    out["grant_types_supported"] = list_of({"authorization_code", "refresh_token"});
    out["code_challenge_methods_supported"] = list_of({"S256"});
    out["token_endpoint_auth_methods_supported"] = ways;
    out["revocation_endpoint_auth_methods_supported"] = ways;
    out["scopes_supported"] = list_of(all_scopes());
    // Only the client registered beforehand: neither dynamic registration nor client metadata documents.
    out["client_id_metadata_document_supported"] = false;
    return out;
}

LocalResponse oauth_error(int status, const std::string& error, const std::string& description = "") {
    Json body = Json::object();
    body["error"] = error;
    if (!description.empty()) body["error_description"] = description;
    LocalResponse out = json_response(body, status);
    out.headers = {{"cache-control", "no-store"}, {"pragma", "no-cache"}};
    if (status == 401) out.headers.emplace_back("www-authenticate", "Basic realm=\"excubitor-remote-mcp\"");
    return out;
}

LocalResponse token_response(const IssuedTokens& tokens) {
    std::string scopes;
    for (const std::string& scope : tokens.scopes) scopes += (scopes.empty() ? "" : " ") + scope;
    Json body = Json::object();
    body["access_token"] = tokens.access;
    body["token_type"] = "Bearer";
    body["expires_in"] = tokens.expires_in_sec;
    body["refresh_token"] = tokens.refresh;
    body["scope"] = scopes;
    LocalResponse out = json_response(body);
    out.headers = {{"cache-control", "no-store"}, {"pragma", "no-cache"}};
    return out;
}

/** The form, or nullopt when the body is none. */
std::optional<QueryList> form_of(const LocalRequest& request) {
    if (!lapilli::text::ascii_lower(request.header("content-type").value_or("")).starts_with("application/x-www-form-urlencoded")) return std::nullopt;
    return lapilli::url::parse_query("?" + request.body);
}

std::string value_of(const QueryList& form, const char* name) { return lapilli::url::query_get(form, name).value_or(""); }

/** RFC 6749 §2.3.1: form-encoded id and secret inside Basic. */
std::optional<std::pair<std::string, std::string>> basic_of(const std::string& header) {
    if (!lapilli::text::ascii_lower(header.substr(0, 6)).starts_with("basic ")) return std::nullopt;
    const auto decoded = lapilli::crypto::base64_decode(lapilli::text::js_trim(header.substr(6)));
    if (!decoded) return std::nullopt;
    const std::size_t colon = decoded->find(':');
    if (colon == std::string::npos) return std::nullopt;
    const auto part = [](std::string text) {
        std::replace(text.begin(), text.end(), '+', ' ');
        return lapilli::url::decode_uri_component(text);
    };
    const auto id = part(decoded->substr(0, colon));
    const auto secret = part(decoded->substr(colon + 1));
    if (!id || !secret) return std::nullopt;
    return std::make_pair(*id, *secret);
}

/** The one registered client, by Basic or in the form. */
bool is_client(const Config& config, const LocalRequest& request, const QueryList& form) {
    const auto basic = basic_of(request.header("authorization").value_or(""));
    const std::string id = basic ? basic->first : value_of(form, "client_id");
    const std::string secret = basic ? basic->second : value_of(form, "client_secret");
    if (id.empty() || secret.empty()) return false;
    const bool same_id = same_secret(id, config.client_id);
    return same_secret(secret, config.client_secret) && same_id;
}

/** "Bearer <token>" */
std::string bearer_of(const std::string& header) {
    const std::string text = lapilli::text::js_trim(header);
    if (text.size() < 8 || lapilli::text::ascii_lower(text.substr(0, 6)) != "bearer" || (text[6] != ' ' && text[6] != '\t')) return "";
    const std::string token = lapilli::text::js_trim(text.substr(7));
    return token.find_first_of(" \t") == std::string::npos ? token : "";
}

struct Refusal {
    /** Shown on a page: nothing goes to an address that is not registered. */
    std::string page;
    /** Sent to the client by redirect. */
    std::string error;
    std::string description;
};

/** What is asked on /oauth/authorize, or why it is refused. */
std::variant<AuthorizeRequest, Refusal> read_authorize(const Config& config, const QueryList& query) {
    const auto get = [&query](const char* name) { return lapilli::url::query_get(query, name); };
    if (get("client_id") != config.client_id) return Refusal{"登録されていない client です。", "", ""};
    AuthorizeRequest out;
    out.client_id = config.client_id;
    out.redirect_uri = get("redirect_uri").value_or("");
    if (std::find(config.redirect_uris.begin(), config.redirect_uris.end(), out.redirect_uri) == config.redirect_uris.end()) {
        return Refusal{"登録されていない redirect_uri です。", "", ""};
    }
    out.state = get("state");
    if (get("response_type") != "code") return Refusal{"", "unsupported_response_type", "response_type must be code"};
    out.code_challenge = get("code_challenge").value_or("");
    if (get("code_challenge_method") != "S256" || !is_code_challenge(out.code_challenge)) return Refusal{"", "invalid_request", "PKCE S256 code_challenge is required"};
    auto scopes = requested_scopes(get("scope"));
    if (!scopes) return Refusal{"", "invalid_scope", "unknown scope"};
    out.scopes = std::move(*scopes);
    out.resource = config.resource();
    if (const auto resource = get("resource"); resource && *resource != out.resource) return Refusal{"", "invalid_target", "unknown resource"};
    return out;
}

/** The Access team's signing keys: https://<team>/cdn-cgi/access/certs, public addresses only, no redirects, 5 s. */
lapilli::Json fetch_access_keys(const std::string& issuer) {
    lapilli::http::ClientRequest request;
    request.url = issuer + "/cdn-cgi/access/certs";
    request.redirect = lapilli::http::RedirectMode::error;
    request.address_policy = lapilli::http::AddressPolicy::public_only;
    request.connect_timeout = request.timeout = std::chrono::seconds(5);
    request.max_body = 256 * 1024;
    const auto response = lapilli::http::fetch(request);
    if (response.status < 200 || response.status >= 300) return Json::object();
    return response.json({request.max_body, 8192, 16});
}

const char* access_reason(backend::AccessError error) {
    using enum backend::AccessError;
    switch (error) {
    case invalid_config: return "invalid_config";
    case malformed: return "malformed";
    case unsupported_alg: return "unsupported_alg";
    case unknown_key: return "unknown_key";
    case bad_signature: return "bad_signature";
    case bad_issuer: return "bad_issuer";
    case bad_audience: return "bad_audience";
    case expired: return "expired";
    case not_yet_valid: return "not_yet_valid";
    case unavailable: return "unavailable";
    }
    return "unavailable";
}

} // namespace

IdentityCheck access_identity(const Config& config, AccessKeysFetch fetch) {
    Json named = Json::object();
    named["teamDomain"] = config.access_team_domain;
    named["audience"] = config.access_audience;
    const auto issuer = backend::access_issuer(named);
    if (!issuer) throw std::runtime_error("remote_mcp.access must be a <team>.cloudflareaccess.com domain and a 64-hex audience tag");
    std::vector<std::string> allowed;
    for (const std::string& email : config.allowed_emails) allowed.push_back(lapilli::text::ascii_lower(email));
    if (!fetch) fetch = fetch_access_keys;
    auto keys = backend::cached_access_keys(*issuer, [base = *issuer, fetch = std::move(fetch)] { return fetch(base); });
    return [named = std::move(named), keys = std::move(keys), allowed = std::move(allowed)](const std::optional<std::string>& jwt) {
        if (!jwt || jwt->empty()) return Identity{std::nullopt, "access_jwt_missing"};
        const auto checked = backend::verify_access(*jwt, named, keys);
        if (const auto* error = std::get_if<backend::AccessError>(&checked)) return Identity{std::nullopt, std::string("access_jwt_") + access_reason(*error)};
        const auto& who = std::get<backend::AccessIdentity>(checked);
        // Only the email claim names the owner; a bare sub (a service token) is nobody here.
        if (who.source != backend::AccessIdentity::Source::email) return Identity{std::nullopt, "email_not_allowed"};
        const std::string email = lapilli::text::ascii_lower(who.subject.value_or(""));
        if (std::find(allowed.begin(), allowed.end(), email) == allowed.end()) return Identity{std::nullopt, "email_not_allowed"};
        return Identity{email, ""};
    };
}

App::App(AppDeps deps)
    : deps_(std::move(deps)), limiter_(deps_.config.rate_limits, deps_.now_ms), confirms_("cfm_", 16, kConfirmTtlMs, 64, deps_.now_ms),
      consents_("consent_", 24, kConsentTtlMs, 32, deps_.now_ms), logins_("crst_", 24, kConsentTtlMs, 32, deps_.now_ms), started_at_(deps_.now_ms()) {
    if (deps_.config.identity == IdentitySource::cernere && !deps_.cernere) throw std::runtime_error("identity cernere without a Cernere login");
}

void App::audit(const char* event, const std::optional<std::string>& subject, const char* outcome, const std::string& reason) const {
    Json line = Json::object();
    line["event"] = event;
    if (subject) line["subject"] = *subject;
    line["outcome"] = outcome;
    if (!reason.empty()) line["reason"] = reason;
    deps_.audit(line);
}

LocalResponse App::answer(const LocalRequest& request) {
    const std::string method = request.method == "HEAD" ? "GET" : request.method;
    const auto is = [&](const char* wanted, std::string_view path) { return method == wanted && request.path == path; };
    if (is("GET", "/health")) {
        Json body = Json::object();
        body["ok"] = true;
        body["service"] = "excubitor-remote-mcp";
        body["started_at"] = iso_time(started_at_);
        return json_response(body);
    }
    if (request.body.size() > kMostBody) return mcp_error(413, -32000, "request body too large");
    if (is("GET", kResourcePath) || is("GET", std::string(kResourcePath) + "/mcp")) return json_response(resource_metadata(deps_.config));
    if (is("GET", kServerPath)) return json_response(server_metadata(deps_.config));
    if (is("GET", kAuthorizePath)) return authorize(request);
    if (is("POST", kAuthorizePath)) return consent(request);
    if (is("GET", kCernereCallbackPath) && deps_.config.identity == IdentitySource::cernere) return cernere_callback(request);
    if (is("POST", "/oauth/token")) return token(request);
    if (is("POST", "/oauth/revoke")) return revoke(request);
    if (is("POST", "/mcp")) return mcp(request);
    if (is("GET", "/mcp") || is("DELETE", "/mcp")) return mcp_error(405, -32000, "method not allowed (stateless MCP: POST only)", {{"allow", "POST"}});
    Json body = Json::object();
    body["error"] = "not_found";
    return json_response(body, 404);
}

namespace {

std::string login_cookie(const std::string& value, int max_age) {
    return std::string(kCernereCookie) + "=" + value + "; Path=/; Max-Age=" + std::to_string(max_age) + "; Secure; HttpOnly; SameSite=Lax";
}

} // namespace

LocalResponse App::start_cernere(const LocalRequest& request) {
    const QueryList query = lapilli::url::parse_query(request.query);
    const auto read = read_authorize(deps_.config, query);
    if (const auto* refusal = std::get_if<Refusal>(&read)) {
        audit("oauth.authorize", std::nullopt, "denied", refusal->page.empty() ? refusal->error : refusal->page);
        if (!refusal->page.empty()) return error_page(400, refusal->page);
        return error_redirect(value_of(query, "redirect_uri"), lapilli::url::query_get(query, "state"), refusal->error, refusal->description);
    }
    LoginAttempt attempt{std::get<AuthorizeRequest>(read), random_token("", 24), random_token("", 32), random_token("brw_", 24)};
    const std::string browser = attempt.browser;
    const std::string nonce = attempt.nonce;
    const std::string verifier = attempt.verifier;
    const std::string state = logins_.put(std::move(attempt));
    audit("oauth.authorize", std::nullopt, "login_at_cernere");
    LocalResponse out;
    out.status = 302;
    out.content_type = "text/plain; charset=UTF-8";
    out.headers = {{"location", deps_.cernere->authorize_url(state, nonce, verifier)},
                   {"set-cookie", login_cookie(browser, static_cast<int>(kConsentTtlMs / 1000))},
                   {"cache-control", "no-store"},
                   {"referrer-policy", "no-referrer"}};
    return out;
}

LocalResponse App::cernere_callback(const LocalRequest& request) {
    if (deps_.store->disabled()) return error_page(503, "リモート MCP は停止中です。");
    if (!limiter_.take("oauth")) return error_page(429, "しばらく待ってから試してください。");
    const QueryList query = lapilli::url::parse_query(request.query);
    const auto attempt = logins_.take(value_of(query, "state"));
    if (!attempt) {
        audit("oauth.cernere", std::nullopt, "denied", "state_unknown");
        return error_page(400, "ログインの要求が見つからないか、期限が切れています。Claude から接続をやり直してください。");
    }
    const std::string browser = cookie_value(request.header("cookie"), kCernereCookie);
    if (browser.empty() || !same_secret(browser, attempt->browser)) {
        // The code came back to another browser than the one sent to log in: someone else's login, not to be used here.
        audit("oauth.cernere", std::nullopt, "denied", "browser_mismatch");
        return error_page(400, "ログインを始めたブラウザと違います。Claude から接続をやり直してください。");
    }
    const AuthorizeRequest& asked = attempt->request;
    if (lapilli::url::query_get(query, "error")) {
        audit("oauth.cernere", std::nullopt, "denied", "cernere_" + value_of(query, "error"));
        return error_redirect(asked.redirect_uri, asked.state, "access_denied", "the login at Cernere did not finish");
    }
    const CernereIdentity who = deps_.cernere->finish(value_of(query, "code"), *attempt);
    if (!who.subject) {
        Json line = Json::object();
        line["event"] = "oauth.cernere";
        line["outcome"] = "denied";
        line["reason"] = who.reason;
        if (!who.seen_subject.empty()) line["cernere_sub"] = who.seen_subject;
        deps_.audit(line);
        if (!who.seen_subject.empty()) {
            return html(403, page("Excubitor", "<h1>許可できません</h1><p>この Cernere の利用者は、Excubitor の操作を許されていません。</p>"
                                                "<p>利用者 ID: <code>" + escaped(who.seen_subject) + "</code></p>"));
        }
        return error_page(403, "Cernere での本人確認を確かめられませんでした。");
    }
    audit("oauth.cernere", who.subject, "ok");
    const std::string id = consents_.put({*who.subject, asked, attempt->browser});
    return html(200, consent_page(id, *who.subject, asked));
}

LocalResponse App::authorize(const LocalRequest& request) {
    if (deps_.store->disabled()) return error_page(503, "リモート MCP は停止中です。");
    if (!limiter_.take("oauth")) return error_page(429, "しばらく待ってから試してください。");
    if (deps_.config.identity == IdentitySource::cernere) return start_cernere(request);
    const Identity who = deps_.identity(request.header(kAccessHeader));
    if (!who.email) {
        audit("oauth.authorize", std::nullopt, "denied", who.reason);
        return error_page(403, "本人確認 (Cloudflare Access) を通っていません。");
    }
    const QueryList query = lapilli::url::parse_query(request.query);
    const auto read = read_authorize(deps_.config, query);
    if (const auto* refusal = std::get_if<Refusal>(&read)) {
        audit("oauth.authorize", who.email, "denied", refusal->page.empty() ? refusal->error : refusal->page);
        if (!refusal->page.empty()) return error_page(400, refusal->page);
        return error_redirect(value_of(query, "redirect_uri"), lapilli::url::query_get(query, "state"), refusal->error, refusal->description);
    }
    const auto& asked = std::get<AuthorizeRequest>(read);
    const std::string id = consents_.put({*who.email, asked});
    return html(200, consent_page(id, *who.email, asked));
}

LocalResponse App::consent(const LocalRequest& request) {
    if (deps_.store->disabled()) return error_page(503, "リモート MCP は停止中です。");
    const bool cernere = deps_.config.identity == IdentitySource::cernere;
    std::optional<std::string> subject;
    if (!cernere) {
        const Identity who = deps_.identity(request.header(kAccessHeader));
        if (!who.email) {
            audit("oauth.consent", std::nullopt, "denied", who.reason);
            return error_page(403, "本人確認 (Cloudflare Access) を通っていません。");
        }
        subject = who.email;
    }
    const QueryList form = lapilli::url::parse_query("?" + request.body);
    const auto shown = consents_.take(value_of(form, "request_id"));
    if (!shown || (subject && shown->email != *subject)) {
        audit("oauth.consent", subject, "denied", "consent_request_unknown");
        return error_page(400, "同意の要求が見つからないか、期限が切れています。最初からやり直してください。");
    }
    if (cernere) {
        // Cernere signs no request here: the answer must come from the browser that logged in and was shown this page.
        const std::string browser = cookie_value(request.header("cookie"), kCernereCookie);
        if (shown->browser.empty() || browser.empty() || !same_secret(browser, shown->browser)) {
            audit("oauth.consent", shown->email, "denied", "browser_mismatch");
            return error_page(403, "ログインしたブラウザからの答えではありません。最初からやり直してください。");
        }
        subject = shown->email;
    }
    const AuthorizeRequest& asked = shown->request;
    if (value_of(form, "decision") != "approve") {
        audit("oauth.consent", subject, "denied", "user_denied");
        return error_redirect(asked.redirect_uri, asked.state, "access_denied", "the user denied the request");
    }
    const std::string code = deps_.store->issue_code({asked.client_id, asked.redirect_uri, asked.code_challenge, asked.scopes, *subject, asked.resource});
    Json line = Json::object();
    line["event"] = "oauth.consent";
    line["subject"] = *subject;
    line["outcome"] = "ok";
    line["scopes"] = list_of(asked.scopes);
    deps_.audit(line);
    QueryList more = {{"code", code}};
    if (asked.state) more.emplace_back("state", *asked.state);
    more.emplace_back("iss", deps_.config.public_base_url);
    LocalResponse out = redirect(asked.redirect_uri, more);
    if (deps_.config.identity == IdentitySource::cernere) out.headers.emplace_back("set-cookie", login_cookie("", 0));
    return out;
}

LocalResponse App::token(const LocalRequest& request) {
    if (deps_.store->disabled()) return oauth_error(503, "temporarily_unavailable");
    if (!limiter_.take("oauth")) return oauth_error(429, "slow_down");
    const auto form = form_of(request);
    if (!form) return oauth_error(400, "invalid_request", "body must be application/x-www-form-urlencoded");
    if (!is_client(deps_.config, request, *form)) {
        audit("oauth.token", std::nullopt, "denied", "invalid_client");
        return oauth_error(401, "invalid_client");
    }
    if (const auto resource = lapilli::url::query_get(*form, "resource"); resource && *resource != deps_.config.resource()) return oauth_error(400, "invalid_target");
    const std::string grant_type = value_of(*form, "grant_type");
    if (grant_type == "authorization_code") {
        const auto grant = deps_.store->consume_code(value_of(*form, "code"));
        if (!grant || grant->client_id != deps_.config.client_id || grant->redirect_uri != value_of(*form, "redirect_uri") ||
            !verify_pkce(value_of(*form, "code_verifier"), grant->code_challenge)) {
            Json line = Json::object();
            line["event"] = "oauth.token";
            line["subject"] = grant ? Json(grant->subject) : Json(nullptr);
            line["outcome"] = "denied";
            line["reason"] = "invalid_code";
            deps_.audit(line);
            return oauth_error(400, "invalid_grant");
        }
        const IssuedTokens tokens = deps_.store->issue_tokens(*grant);
        Json line = Json::object();
        line["event"] = "oauth.token";
        line["subject"] = grant->subject;
        line["outcome"] = "ok";
        line["grant"] = "authorization_code";
        deps_.audit(line);
        return token_response(tokens);
    }
    if (grant_type == "refresh_token") {
        const auto turned = deps_.store->rotate(value_of(*form, "refresh_token"), deps_.config.client_id);
        if (const auto* refusal = std::get_if<RefreshRefused>(&turned)) {
            audit("oauth.refresh", std::nullopt, "denied", refusal->reason);
            return oauth_error(400, "invalid_grant");
        }
        audit("oauth.refresh", std::nullopt, "ok");
        return token_response(std::get<IssuedTokens>(turned));
    }
    return oauth_error(400, "unsupported_grant_type");
}

LocalResponse App::revoke(const LocalRequest& request) {
    if (!limiter_.take("oauth")) return oauth_error(429, "slow_down");
    const auto form = form_of(request);
    if (!form) return oauth_error(400, "invalid_request");
    if (!is_client(deps_.config, request, *form)) return oauth_error(401, "invalid_client");
    deps_.store->revoke(value_of(*form, "token"), deps_.config.client_id);
    audit("oauth.revoke", std::nullopt, "ok");
    // RFC 7009 §2.2: 200 for a token nobody knows, too.
    LocalResponse out;
    out.content_type = "text/plain; charset=UTF-8";
    out.headers = {{"cache-control", "no-store"}, {"pragma", "no-cache"}};
    return out;
}

LocalResponse App::mcp(const LocalRequest& request) {
    if (!request.header("origin").value_or("").empty()) return mcp_error(403, -32000, "browser origins are not accepted");
    if (deps_.store->disabled()) return mcp_error(503, -32000, "remote MCP is disabled");
    const std::string metadata = "Bearer resource_metadata=\"" + deps_.config.public_base_url + kResourcePath + "/mcp\"";
    const std::string bearer = bearer_of(request.header("authorization").value_or(""));
    if (bearer.empty()) return mcp_error(401, -32000, "authorization required", {{"www-authenticate", metadata}});
    const auto token = deps_.store->verify(bearer);
    if (!token || token->resource != deps_.config.resource()) {
        audit("mcp.auth", std::nullopt, "denied", token ? "wrong_audience" : "invalid_token");
        return mcp_error(401, -32000, "invalid token", {{"www-authenticate", metadata + ", error=\"invalid_token\""}});
    }
    const auto tools = [&] {
        ToolDeps deps;
        deps.config = &deps_.config;
        deps.confirms = &confirms_;
        deps.limiter = &limiter_;
        deps.audit = deps_.audit;
        deps.fetch = deps_.fetch;
        return std::make_shared<const RemoteTools>(std::move(deps), token->subject, token->scopes);
    };
    return answer_mcp_post(request, tools);
}

} // namespace excubitor::remote_mcp
