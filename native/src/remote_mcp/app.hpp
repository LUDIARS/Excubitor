// Domain: mcp-server
// The remote MCP server's HTTP side (src/remote-mcp/app.ts and its routers): what Duet (claude.ai) reaches through Excubitor's public entrance.
//   GET  /health                                         without the database
//   GET  /api/health                                     {ok, service, version}; not for who comes through Cloudflare
//   GET  /.well-known/oauth-protected-resource[/mcp]     RFC 9728
//   GET  /.well-known/oauth-authorization-server         RFC 8414
//   GET, POST /oauth/authorize                           the owner alone (Cloudflare Access), then the consent page
//   POST /oauth/token, /oauth/revoke                     one client, registered beforehand; PKCE S256
//   POST /mcp                                            with an access token made for this server; no browser
#pragma once

#include "backend/http_relay.hpp"
#include "remote_mcp/config.hpp"
#include "remote_mcp/pending.hpp"
#include "remote_mcp/token_store.hpp"
#include "remote_mcp/tools.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::remote_mcp {

/** Who opened the authorize page: the e-mail, or why nobody is believed. */
struct Identity {
    std::optional<std::string> email;
    std::string reason;
};
/** Checks a Cf-Access-Jwt-Assertion header. */
using IdentityCheck = std::function<Identity(const std::optional<std::string>& jwt)>;
/** The Access application of `config`, its mails only. Throws std::runtime_error when the config names none. */
IdentityCheck access_identity(const Config& config);

struct AppDeps {
    Config config;
    TokenStore* store = nullptr;
    IdentityCheck identity;
    AuditLog audit;
    /** What /api/health says is running: EXCUBITOR_SERVICE_VERSION as Excubitor gave it. */
    std::string version = "unknown";
    Clock now_ms;
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
};

class App {
public:
    explicit App(AppDeps deps);
    /** Answers every request. */
    backend::LocalResponse answer(const backend::LocalRequest& request);

private:
    backend::LocalResponse authorize(const backend::LocalRequest& request);
    backend::LocalResponse consent(const backend::LocalRequest& request);
    backend::LocalResponse token(const backend::LocalRequest& request);
    backend::LocalResponse revoke(const backend::LocalRequest& request);
    backend::LocalResponse mcp(const backend::LocalRequest& request);
    void audit(const char* event, const std::optional<std::string>& subject, const char* outcome, const std::string& reason = "") const;

    AppDeps deps_;
    RateLimiter limiter_;
    ConfirmTokens confirms_;
    ConsentRequests consents_;
    long long started_at_;
};

} // namespace excubitor::remote_mcp
