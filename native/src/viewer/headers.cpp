// Domain: viewer
// @spec Ex Viewer
#include "viewer/headers.hpp"

#include "common/node_base64.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <array>
#include <string_view>
#include <vector>

namespace excubitor::viewer {
namespace {

using lapilli::text::ascii_lower;
using lapilli::text::js_split;
using lapilli::text::js_trim;

void strip_hop_headers(HttpHead& head) {
    const std::string* connection = head.find("connection");
    std::vector<std::string> names = js_split(ascii_lower(connection == nullptr ? "" : *connection), ",");
    for (const char* name : {"connection", "keep-alive", "proxy-authenticate", "proxy-authorization", "te", "trailer", "transfer-encoding", "upgrade"}) names.emplace_back(name);
    for (const std::string& name : names) head.erase(js_trim(name));
}

/** What only this machine or the tunnel may say. */
bool is_private(const std::string& name) {
    return name == "authorization" || name == "host" || name == "forwarded" || name == "x-real-ip" || name.starts_with("x-forwarded-") || name.starts_with("cf-") ||
           name.starts_with("x-excubitor-");
}

std::string cookie_prefix(const Target& target) { return "exv_" + target.code + "."; }

bool is_token(std::string_view name) {
    constexpr std::string_view kMarks = "!#$%&'*+-.^_`|~";
    return !name.empty() && std::all_of(name.begin(), name.end(), [&](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || kMarks.find(c) != std::string_view::npos;
    });
}

/** The service's own cookies with their own names. */
std::string own_cookies(const HttpHead& incoming, const Target& target) {
    const std::string* all = incoming.find("cookie");
    if (all == nullptr) return "";
    const std::string prefix = cookie_prefix(target);
    std::string out;
    for (const std::string& part : js_split(*all, ";")) {
        const std::string cookie = js_trim(part);
        const auto split = cookie.find('=');
        if (!cookie.starts_with(prefix) || split == std::string::npos) continue;
        const std::string name = node_base64::decode(std::string_view(cookie).substr(prefix.size(), split - prefix.size()));
        if (is_token(name)) out += (out.empty() ? "" : "; ") + name + cookie.substr(split);
    }
    return out;
}

/** Null when the cookie has no name. */
std::string viewer_cookie(const std::string& cookie, const Target& target) {
    std::vector<std::string> parts = js_split(cookie, ";");
    const std::string first = parts.front();
    parts.erase(parts.begin());
    const auto split = first.find('=');
    if (split == std::string::npos || split == 0) return "";
    std::string path = "/";
    bool named = false;
    std::string attributes;
    bool some = false;
    for (const std::string& part : parts) {
        const auto equals = part.find('=');
        const std::string key = equals == std::string::npos ? "" : ascii_lower(js_trim(part.substr(0, equals)));
        if (key == "path" && !named) {
            named = true;
            const std::string given = js_trim(part.substr(equals + 1));
            if (given.starts_with('/')) path = given;
        }
        if (key == "path" || key == "domain") continue;
        attributes += (some ? ";" : "") + part;
        some = true;
    }
    return cookie_prefix(target) + lapilli::crypto::base64url_encode(js_trim(first.substr(0, split))) + first.substr(split) + "; Path=" + target.prefix + path + ";" + attributes;
}

} // namespace

bool is_cross_app(const HttpHead& head, const Target& target) {
    const auto text = [&head](const char* name) {
        const std::string* value = head.find(name);
        return value == nullptr ? std::string() : *value;
    };
    if (text("sec-fetch-site") != "same-origin") return false;
    const std::string mode = text("sec-fetch-mode");
    // A handshake has no Referer.
    if (mode == "websocket") return false;
    const auto referer = lapilli::url::parse(text("referer"));
    if (!referer) return true;
    const std::string& path = referer->pathname;
    const auto below = [&path](const std::string& prefix) { return path == prefix || path.starts_with(prefix + "/"); };
    if (below(target.prefix) || std::any_of(target.origins.begin(), target.origins.end(), [&below](const auto& origin) { return below(origin.second); })) return false;
    // From the viewer's own page and Excubitor's Monitor one may go anywhere.
    return !(mode == "navigate" && (path == "/viewer/" || path.starts_with("/viewer/apps/excubitor/")));
}

HttpHead upstream_head(const HttpHead& incoming, const Target& target, bool with_cookies) {
    HttpHead head = incoming;
    strip_hop_headers(head);
    std::vector<std::string> names;
    for (const auto& [name, value] : head.fields()) {
        if (is_private(name)) names.push_back(name);
    }
    for (const std::string& name : names) head.erase(name);
    head.erase("cookie");
    if (const std::string cookies = with_cookies ? own_cookies(incoming, target) : ""; !cookies.empty()) head.set("cookie", cookies);
    head.set("accept-encoding", "identity");
    head.set("x-forwarded-prefix", target.prefix);
    // The Origin stays as it came: a caller from outside must not gain what a page of this machine may do.
    head.set("host", target.upstream.host());
    return head;
}

void to_viewer_head(HttpHead& head, const Target& target) {
    std::vector<std::string> cookies;
    for (const auto& [name, value] : head.fields()) {
        if (name == "set-cookie") cookies.push_back(viewer_cookie(value, target));
    }
    strip_hop_headers(head);
    head.erase("set-cookie");
    for (const std::string& cookie : cookies) {
        if (!cookie.empty()) head.add("set-cookie", cookie);
    }
    if (const std::string* location = head.find("location"); location != nullptr && !location->empty()) head.set("location", viewer_url(*location, target));
    // No answer of a service may settle anything for the whole origin.
    for (const char* name : {"service-worker-allowed", "clear-site-data", "alt-svc", "content-length"}) head.erase(name);
    head.set("cache-control", "no-store");
    head.set("referrer-policy", "same-origin");
}

} // namespace excubitor::viewer
