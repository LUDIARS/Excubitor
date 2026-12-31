// Domain: http-api
// Browser-origin boundary decisions for the management API (src/security/browser-allowlist.ts, pure).
// Default (empty allowlist): loopback Host only. An administrator lists exact origins in
// EXCUBITOR_ADMIN_ALLOWED_ORIGINS (per-site env). Host / Origin are client-chosen, so they only bound
// browsers: every request on a public host must also carry a verified Cloudflare Access JWT.
#pragma once

#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::security {

inline constexpr const char* kBrowserAllowlistEnv = "EXCUBITOR_ADMIN_ALLOWED_ORIGINS";

struct BrowserAllowlist {
    /** Exact origins (`scheme://host[:port]`, lower case, default port omitted). */
    std::set<std::string> origins;
    /** Host header values derived from the origins. */
    std::set<std::string> hosts;
    /** Public hosts: requests on them must carry a verified Cloudflare Access JWT. */
    std::set<std::string> access_hosts;
};

struct ParsedAllowlist {
    BrowserAllowlist allowlist;
    /** Entries that were refused (they never widen the list). */
    std::vector<std::string> invalid;
};

/** Loopback, RFC 1918, CGNAT (Tailscale), link-local, IPv6 ULA / link-local and *.ts.net names. */
bool is_private_network_hostname(std::string_view hostname);

/** parseBrowserAllowlist(raw): a comma separated list of origins. */
ParsedAllowlist parse_browser_allowlist(std::string_view raw);

/** Removes the public origins (no Cloudflare Access configuration can verify them). */
BrowserAllowlist without_public_origins(const BrowserAllowlist& allowlist);

struct BrowserRequest {
    std::string host;
    /** "http:" */
    std::string protocol = "http:";
    std::optional<std::string> origin;
    std::optional<std::string> sec_fetch_site;
};

struct BrowserDecision {
    /** nullopt = allowed; else invalid_host / invalid_origin / cross_site_request. */
    std::optional<std::string> error;
    bool requires_access = false;
};

BrowserDecision evaluate_browser_request(const BrowserRequest& request, const BrowserAllowlist& allowlist);

} // namespace excubitor::security
