// Domain: mcp-server
// The owner's login at Cernere, for the consent page behind CloudFront (spec/feature/remote-mcp-duet.md §17).
// This server is an OIDC client of the C++ Cernere: authorization code, PKCE S256, nonce, client_secret_basic, an RS256 id_token.
//
//   GET /oauth/authorize (from Duet) → 302 to <issuer>/oidc/authorize (state, nonce, PKCE; a __Host- cookie on this browser)
//   → Cernere's passkey login and its own consent screen → GET /oauth/cernere/callback?code&state
//   → POST <issuer or backchannel>/oidc/token → id_token checked here → the consent page of this server, as with Access.
//
// The OAuth with Duet does not change: only who may see the consent page is decided another way.
#pragma once

#include "backend/access_jwt.hpp"
#include "remote_mcp/config.hpp"
#include "remote_mcp/pending.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>

#include <functional>
#include <optional>
#include <string>

namespace excubitor::remote_mcp {

/** Where Cernere sends the browser back. */
inline constexpr const char* kCernereCallbackPath = "/oauth/cernere/callback";
/** The browser that was sent to Cernere, and later the one shown the consent page. */
inline constexpr const char* kCernereCookie = "__Host-exrm_login";

using HttpFetch = std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>;

/** Who came back from Cernere: the sub when they may go on, or why not (and the sub, to show them). */
struct CernereIdentity {
    std::optional<std::string> subject;
    std::string reason;
    /** The sub of a valid id_token of someone not allowed, so the owner can read their own and put it in the config. */
    std::string seen_subject;
};

class CernereLogin {
public:
    /** `fetch` reaches Cernere (the issuer, or the backchannel); `now_ms` is wall time. */
    CernereLogin(Config config, HttpFetch fetch, Clock now_ms);
    CernereLogin(const CernereLogin&) = delete;
    CernereLogin& operator=(const CernereLogin&) = delete;

    /** The address of Cernere's authorize endpoint for one attempt. */
    [[nodiscard]] std::string authorize_url(const std::string& state, const std::string& nonce, const std::string& verifier) const;

    /** The code exchanged and the id_token checked: issuer, audience, times, nonce, signature, then the allow list. */
    [[nodiscard]] CernereIdentity finish(const std::string& code, const LoginAttempt& attempt) const;

private:
    /** <backchannel or issuer> + path. */
    [[nodiscard]] std::string server_url(const std::string& path) const;
    [[nodiscard]] lapilli::Json keys_document() const;

    Config config_;
    HttpFetch fetch_;
    Clock now_ms_;
    backend::AccessKeys keys_;
};

/** Cernere's own fetch: the issuer on public addresses, or the backchannel on loopback; no redirects, 5 s. */
lapilli::http::ClientResponse fetch_cernere(const Config& config, lapilli::http::ClientRequest request);

/** The value of one cookie, or empty. */
std::string cookie_value(const std::optional<std::string>& header, const std::string& name);

} // namespace excubitor::remote_mcp
