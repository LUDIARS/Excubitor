// Domain: mcp-server
// The remote MCP server's HTTP side (src/remote-mcp/app.ts and its routers): what Duet (claude.ai) reaches through Excubitor's public entrance.
//   GET  /health                                         without the database
//   GET  /.well-known/oauth-protected-resource[/mcp]     RFC 9728
//   GET  /.well-known/oauth-authorization-server         RFC 8414
//   GET, POST /oauth/authorize                           the owner alone (Cloudflare Access, or a login at Cernere), then the consent page
//   GET  /oauth/cernere/callback                         back from Cernere (identity cernere only)
//   POST /oauth/token, /oauth/revoke                     one client, registered beforehand; PKCE S256
//   POST /mcp                                            with an access token made for this server; no browser
#pragma once

#include "remote_mcp/cernere.hpp"
#include "remote_mcp/config.hpp"
#include "remote_mcp/http.hpp"
#include "remote_mcp/pending.hpp"
#include "remote_mcp/token_store.hpp"
#include "remote_mcp/tools.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace excubitor::remote_mcp {

/** Who opened the authorize page: the e-mail, or why nobody is believed. */
struct Identity {
    std::optional<std::string> email;
    std::string reason;
};
/** Checks a Cf-Access-Jwt-Assertion header (the identity source at the AWS entrance is not decided yet; see the spec). */
using IdentityCheck = std::function<Identity(const std::optional<std::string>& jwt)>;
/** The Access application of `config`, its mails only. Throws std::runtime_error when the config names none. */
/** The Access team's signing keys (the JWKS document) for an issuer "https://<team>". */
using AccessKeysFetch = std::function<lapilli::Json(const std::string& issuer)>;
/** Unset `fetch`: https://<team>/cdn-cgi/access/certs. Only the lab build passes another (native/tests/remote_mcp_e2e.py). */
IdentityCheck access_identity(const Config& config, AccessKeysFetch fetch = {});

struct AppDeps {
    Config config;
    TokenStore* store = nullptr;
    IdentityCheck identity;
    /** Set when config.identity is cernere; `identity` is then not asked. */
    std::shared_ptr<const CernereLogin> cernere;
    AuditLog audit;
    Clock now_ms;
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
};

class App {
public:
    explicit App(AppDeps deps);
    /** Answers every request. */
    Response answer(const Request& request);

private:
    Response authorize(const Request& request);
    Response start_cernere(const Request& request);
    Response consent(const Request& request);
    Response cernere_callback(const Request& request);
    Response token(const Request& request);
    Response revoke(const Request& request);
    Response mcp(const Request& request);
    void audit(const char* event, const std::optional<std::string>& subject, const char* outcome, const std::string& reason = "") const;

    AppDeps deps_;
    RateLimiter limiter_;
    ConfirmTokens confirms_;
    ConsentRequests consents_;
    LoginAttempts logins_;
    long long started_at_;
};

} // namespace excubitor::remote_mcp
