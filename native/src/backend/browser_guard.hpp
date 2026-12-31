// Domain: http-api
#pragma once

#include <lapilli/url.hpp>
#include "backend/http_relay.hpp"
#include <charconv>
#include <string_view>

namespace excubitor::backend {

// SPEC-SECURITY-BROWSER-ALLOWLIST. Only the loopback browser boundary can be
// satisfied here. Neither success nor delegation is an application identity.
enum class BrowserGate { local, delegate, invalid_host, invalid_origin, cross_site, json_required, local_origin_required };

inline bool guarded_path(std::string_view path) {
    return path == "/mcp" || path == "/api" || path.starts_with("/api/");
}

inline bool canonical_loopback(std::string_view host) {
    for (std::string_view name : {"localhost", "127.0.0.1", "[::1]"}) {
        if (host == name) return true;
        if (!host.starts_with(name) || host[name.size()] != ':') continue;
        const auto port = host.substr(name.size() + 1);
        // URL("http://...") drops the default port and normalizes leading zeros.
        if (port.empty() || port == lapilli::url::default_port("http:") || (port.size() > 1 && port.front() == '0')) return false;
        std::uint16_t number{};
        auto [end, ec] = std::from_chars(port.data(), port.data() + port.size(), number);
        return ec == std::errc{} && end == port.data() + port.size();
    }
    return false;
}

inline bool visibility_path(std::string_view path) {
    constexpr std::string_view prefix = "/api/v1/vault/entries/", suffix = "/visibility";
    if (!path.starts_with(prefix) || !path.ends_with(suffix) || path.size() <= prefix.size() + suffix.size())
        return false;
    return path.find('/', prefix.size()) == path.size() - suffix.size();
}

inline BrowserGate browser_gate(const LocalRequest& r, bool site_policy) {
    using enum BrowserGate;
    const bool visibility = visibility_path(r.path);
    if (visibility && (!r.origin || r.origin->empty() || (r.fetch_site && *r.fetch_site != "same-origin")))
        return local_origin_required;
    if (r.ambiguous || !r.host || r.host->empty()) return invalid_host;
    if (!canonical_loopback(*r.host)) return site_policy ? delegate : invalid_host;
    if (r.origin && *r.origin != "http://" + *r.host) {
        if (site_policy && *r.origin == "https://" + *r.host) return delegate;
        return visibility ? local_origin_required : invalid_origin;
    }
    if (r.fetch_site && !r.fetch_site->empty() && *r.fetch_site != "same-origin" && *r.fetch_site != "none")
        return cross_site;
    if (r.method != "GET" && r.method != "HEAD" && r.method != "OPTIONS" && r.has_body && !r.json_media)
        return json_required;
    return local;
}

inline std::optional<LocalResponse> browser_rejection(BrowserGate gate) {
    using enum BrowserGate;
    const char* error = "invalid_host";
    switch (gate) {
        case local: case delegate: return std::nullopt;
        case invalid_host: break;
        case invalid_origin: error = "invalid_origin"; break;
        case cross_site: error = "cross_site_request"; break;
        case json_required: error = "json_required"; break;
        case local_origin_required: error = "local_origin_required"; break;
    }
    LocalResponse response;
    response.status = gate == json_required ? 415 : 403;
    response.body = std::string(R"({"error":")") + error + R"("})";
    return response;
}
} // namespace excubitor::backend
