// Domain: http-api
// The HTTP routes of the backend's features. A route is a method and a path pattern as Hono writes it
// ("/api/v1/services/:code/logs"); a request no route takes is not answered here. In front of them, as in
// the Node version:
//   - under /api/ and on /mcp, localBrowserGuard (src/security/local-browser-guard.ts): the Host /
//     Origin / Sec-Fetch-Site check, the Cloudflare Access JWT on public hosts, and application/json
//     for every method but GET / HEAD / OPTIONS
//   - installRequestLogging (src/index.ts): "request start" / "request complete" lines of excubitor.http
//     and the x-excubitor-request-id header
//   - an exception becomes 500 {"error":"internal_server_error","message":...}
#pragma once

#include "backend/http_relay.hpp"
#include "security/browser_allowlist.hpp"

#include <lapilli/json.hpp>
#include <lapilli/url.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::backend {

/** One request for a route's handler. */
struct ApiRequest {
    const HttpRequest& http;
    /** The ":name" parts of the pattern, percent-decoded. */
    std::map<std::string, std::string> params;
    lapilli::url::QueryList query;

    /** c.req.param(name); "" when the pattern has none. */
    [[nodiscard]] std::string param(const std::string& name) const;
    /** c.req.query(name). */
    [[nodiscard]] std::optional<std::string> query_value(std::string_view name) const;
    /** c.req.json().catch(() => ({})): the body as JSON, {} when it is not JSON. */
    [[nodiscard]] lapilli::Json json_or_empty() const;
    /** c.req.json().catch(() => null) */
    [[nodiscard]] lapilli::Json json_or_null() const;
    /** ?window_min= as a number of minutes, 1 .. 1440; 120 when it is missing or no number. */
    [[nodiscard]] double window_minutes() const;
    /** x-excubitor-actor, else `fallback`. */
    [[nodiscard]] std::string actor(const std::string& fallback = "anonymous") const;
};

using ApiHandler = std::function<LocalResponse(const ApiRequest&)>;

/** c.json(value, status). */
LocalResponse json_response(const lapilli::Json& value, int status = 200);

struct ApiRouterOptions {
    security::BrowserAllowlist allowlist;
    /** Verifies a Cloudflare Access JWT; unset refuses every public host. */
    std::function<bool(const std::string& token)> verify_access;
    /** excubitor.http log line (pino levels). */
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
    std::function<std::string()> new_id;
    std::function<long long()> now_ms;
    /** EXCUBITOR_SLOW_REQUEST_MS */
    long long slow_ms = 5000;
};

class ApiRouter {
public:
    explicit ApiRouter(ApiRouterOptions options);

    /** Adds a route. `method` GET also answers HEAD, "ALL" every method. The first match wins. */
    void add(const std::string& method, const std::string& pattern, ApiHandler handler);

    /** The answer, or nullopt when no route takes the request. */
    [[nodiscard]] std::optional<LocalResponse> handle(const HttpRequest& request) const;

    /** True when a route takes this method and path. */
    [[nodiscard]] bool takes(const std::string& method, const std::string& path) const;

    /** localBrowserGuard: the refusal, or nullopt when the request may pass. */
    [[nodiscard]] std::optional<LocalResponse> guard(const HttpRequest& request) const;

private:
    struct Route {
        std::string method;
        std::vector<std::string> segments;
        ApiHandler handler;
    };

    /** The first route for this method and path (its ":name" parts go to `params`), or null. */
    const Route* find(const std::string& method, const std::string& path, std::map<std::string, std::string>& params) const;

    ApiRouterOptions options_;
    std::vector<Route> routes_;
};

/** Matches a path against a pattern's segments (":name" takes one non-empty segment, a last "*" the rest). */
std::optional<std::map<std::string, std::string>> match_path(const std::vector<std::string>& segments, std::string_view path);

/** True when the client names this machine itself: loopback in Host, and in Origin when there is one. */
bool is_local_request(const HttpRequest& request);

/** redactedQuery: secret-looking names hidden, values cut at 200; null without a query. */
lapilli::Json redacted_query(const lapilli::url::QueryList& query);

} // namespace excubitor::backend
