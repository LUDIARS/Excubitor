// Domain: viewer
// A service's pages, styles and modules as the viewer gives them (src/viewer/rewrite.ts): what points at the root of the service
// points below its prefix, and every page loads the viewer's two scripts first.
#pragma once

#include "common/http_head.hpp"
#include "viewer/target.hpp"

#include <string>
#include <string_view>

namespace excubitor::viewer {

/** url(...) */
std::string rewrite_css(std::string_view text, const Target& target);
/** The names in import and export; other strings and comments stay. */
std::string rewrite_modules(std::string_view text, const Target& target);
/** `nonce` lets the viewer's scripts through the page's own policy, in `head` and in the page. */
std::string rewrite_html(std::string_view text, const Target& target, HttpHead& head, const std::string& nonce);

} // namespace excubitor::viewer
