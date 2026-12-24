// Domain: http-api
#include "security/browser_allowlist.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

namespace excubitor::security {

namespace {

bool is_loopback_name(std::string_view name) { return name == "localhost" || name == "127.0.0.1" || name == "[::1]"; }

bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

/** The text up to the first ':' of an IPv6 address, when it is 1 to 4 hex digits. */
std::string_view first_group(std::string_view address) {
    const auto colon = address.find(':');
    if (colon == std::string_view::npos || colon == 0 || colon > 4) return {};
    for (const char c : address.substr(0, colon)) {
        if (!is_hex(c)) return {};
    }
    return address.substr(0, colon);
}

std::optional<std::string> origin_host(const std::string& origin) {
    const auto url = lapilli::url::parse(origin);
    return url ? std::optional(url->host()) : std::nullopt;
}

} // namespace

bool is_private_network_hostname(std::string_view hostname) {
    const std::string name = lapilli::text::ascii_lower(hostname);
    if (is_loopback_name(name) || lapilli::text::ends_with(name, ".ts.net")) return true;
    if (const auto v4 = lapilli::url::parse_ipv4(name)) {
        const unsigned a = *v4 >> 24;
        const unsigned b = (*v4 >> 16) & 0xFF;
        return a == 10 || a == 127 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) ||
               (a == 100 && b >= 64 && b <= 127) || (a == 169 && b == 254);
    }
    if (name.size() > 2 && name.front() == '[' && name.back() == ']') {
        const std::string_view group = first_group(std::string_view(name).substr(1, name.size() - 2));
        // /^f[cd][0-9a-f]{0,2}:/ and /^fe[89ab][0-9a-f]?:/
        if (group.size() >= 2 && group[0] == 'f' && (group[1] == 'c' || group[1] == 'd')) return true;
        return group.size() >= 3 && group[0] == 'f' && group[1] == 'e' &&
               (group[2] == '8' || group[2] == '9' || group[2] == 'a' || group[2] == 'b');
    }
    return false;
}

ParsedAllowlist parse_browser_allowlist(std::string_view raw) {
    ParsedAllowlist out;
    for (const std::string& part : lapilli::text::split(raw, ',')) {
        const std::string entry = lapilli::text::js_trim(part);
        if (entry.empty()) continue;
        const auto url = lapilli::url::parse(entry);
        if (!url || (url->protocol != "http:" && url->protocol != "https:") || !url->username.empty() || !url->password.empty() ||
            !url->search.empty() || !url->hash.empty() || url->pathname != "/" || entry.find('*') != std::string::npos) {
            out.invalid.push_back(entry);
            continue;
        }
        out.allowlist.origins.insert(url->origin());
        out.allowlist.hosts.insert(url->host());
        if (!is_private_network_hostname(url->hostname)) out.allowlist.access_hosts.insert(url->host());
    }
    return out;
}

BrowserAllowlist without_public_origins(const BrowserAllowlist& allowlist) {
    BrowserAllowlist out;
    for (const auto& origin : allowlist.origins) {
        if (!allowlist.access_hosts.contains(origin_host(origin).value_or(""))) out.origins.insert(origin);
    }
    for (const auto& host : allowlist.hosts) {
        if (!allowlist.access_hosts.contains(host)) out.hosts.insert(host);
    }
    return out;
}

BrowserDecision evaluate_browser_request(const BrowserRequest& request, const BrowserAllowlist& allowlist) {
    const auto refused = [](const char* error) { return BrowserDecision{std::string(error), false}; };
    const auto url = lapilli::url::parse("http://" + request.host);
    if (!url || url->host() != lapilli::text::ascii_lower(request.host) || !url->username.empty() || !url->password.empty()) {
        return refused("invalid_host");
    }
    const bool loopback = is_loopback_name(url->hostname) && url->host() == request.host;
    if (!loopback && !allowlist.hosts.contains(url->host())) return refused("invalid_host");
    if (request.origin) {
        const bool same_loopback = loopback && *request.origin == request.protocol + "//" + request.host;
        // An allowed origin may only address its own host (no cross-posting into loopback or another site).
        const bool allowed = allowlist.origins.contains(*request.origin) && origin_host(*request.origin) == url->host();
        if (!same_loopback && !allowed) return refused("invalid_origin");
    }
    if (request.sec_fetch_site && !request.sec_fetch_site->empty() && *request.sec_fetch_site != "same-origin" &&
        *request.sec_fetch_site != "none") {
        return refused("cross_site_request");
    }
    return {std::nullopt, !loopback && allowlist.access_hosts.contains(url->host())};
}

} // namespace excubitor::security
