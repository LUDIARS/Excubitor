// Domain: viewer
// What the viewer changes about a request and its answer (src/viewer/headers.ts, isolation.ts). Every service has its own cookies,
// named "exv_<code>.<base64url of the name>" in the browser; one service's page does not use another one's.
#pragma once

#include "common/http_head.hpp"
#include "viewer/target.hpp"

namespace excubitor::viewer {

/**
 * isCrossAppRequest: from a page of another service on this origin (or from one that cannot be told), by Sec-Fetch-Site and
 * Referer. It stops a plain fetch or form, not an attack made for it: pages of one origin can reach into each other.
 */
bool is_cross_app(const HttpHead& head, const Target& target);

/** upstreamHeaders: as the service gets them. */
HttpHead upstream_head(const HttpHead& incoming, const Target& target, bool with_cookies);

/** viewerHeaders: as the browser gets them. */
void to_viewer_head(HttpHead& head, const Target& target);

} // namespace excubitor::viewer
