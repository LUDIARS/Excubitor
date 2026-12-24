// Domain: intrusion
#include "intrusion/gateway.hpp"

#include "common/reverse_proxy.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <map>
#include <stdexcept>
#include <utility>
#include <vector>

namespace excubitor::intrusion {
namespace {

constexpr std::size_t kMostTargetBytes = 8192;

/** A route with what is worked out once. */
struct Entry {
    Route route;
    ProxyOrigin origin;
    std::vector<netwatch::CidrRange> sources;
};

ProxyOrigin origin_of(const std::string& text) {
    const auto url = lapilli::url::parse(text);
    if (!url) throw std::runtime_error("unsupported origin");
    return {url->protocol == "https:", url->bare_hostname(), url->effective_port()};
}

} // namespace

struct Gateway::Impl {
    explicit Impl(GatewayOptions given)
        : options(std::move(given)), proxy({.port = options.port, .name = "intrusion gateway", .decide = [this](ProxyRequest request) { return decide(std::move(request)); }, .on_failure = options.on_failure}) {
        for (const Route& route : options.config.routes) {
            entries[route.key()] = {route, origin_of(route.origin), route.foreign_sources ? compile_ranges(route.foreign_sources->cidrs) : std::vector<netwatch::CidrRange>{}};
        }
    }

    GatewayOptions options;
    std::map<std::string, Entry> entries;
    ReverseProxy proxy;

    const Entry* entry_of(const ProxyRequest& request) const;
    Access access_of(const Entry& entry, const ProxyRequest& request) const;
    ProxyDecision decide(ProxyRequest request) const;
};

const Entry* Gateway::Impl::entry_of(const ProxyRequest& request) const {
    const std::string& target = request.target;
    // Exactly one Host, and nothing that names another authority.
    if (request.head.given("host") != 1 || target.empty() || target.front() != '/' || target.starts_with("//") || target.size() > kMostTargetBytes) return nullptr;
    const auto found = entries.find(lapilli::text::ascii_lower(*request.head.find("host")));
    return found == entries.end() ? nullptr : &found->second;
}

Access Gateway::Impl::access_of(const Entry& entry, const ProxyRequest& request) const {
    const HttpHead& head = request.head;
    Access access;
    access.service = entry.route.service;
    access.hostname = entry.route.hostname;
    access.client_ip = head.text("cf-connecting-ip");
    access.country = head.text("cf-ipcountry");
    access.path = from_latin1(request.target.substr(0, request.target.find('?')));
    access.method = request.method;
    access.at = options.now_ms();
    access.request_id = options.new_id();
    access.foreign_paths = entry.route.foreign_paths;
    access.foreign_header = has_any_header(entry.route.foreign_headers, head);
    if (entry.route.foreign_sources) {
        access.source_paths = entry.route.foreign_sources->paths;
        access.source_matched = in_ranges(entry.sources, access.client_ip);
    }
    return access;
}

ProxyDecision Gateway::Impl::decide(ProxyRequest request) const {
    const Entry* entry = entry_of(request);
    Access access;
    bool allowed = false;
    if (entry != nullptr) {
        access = access_of(*entry, request);
        const Visitor visitor = visitor_of(request.head.text("cf-ray"), request.head.text("user-agent"), request.head.text("accept-language"));
        access.cf_ray = visitor.cf_ray;
        if (options.on_access) options.on_access(access, visitor);
        allowed = options.guard->inspect(access);
    }
    if (!allowed) {
        if (request.upgrade) return ProxyDrop{};
        return bare_answer(options.guard->rejection_status());
    }
    if (request.upgrade && lapilli::text::ascii_lower(request.head.text("upgrade")) != "websocket") return ProxyDrop{};
    // The name the tunnel picked the route by is not the origin's.
    request.head.set("host", entry->route.origin_host());
    return ProxyForward{.origin = entry->origin,
                        .target = std::move(request.target),
                        .head = std::move(request.head),
                        .on_answer =
                            [guard = options.guard, access = std::move(access)](int status, HttpHead&) -> std::optional<ProxyTransform> {
                            guard->response(access, status);
                            return std::nullopt;
                        },
                        .unreachable = bare_answer(502)};
}

Gateway::Gateway(GatewayOptions options) : impl_(std::make_shared<Impl>(std::move(options))) {}

Gateway::~Gateway() { stop(); }

void Gateway::start() { impl_->proxy.start(); }

void Gateway::close_connections() { impl_->proxy.close_connections(); }

void Gateway::stop() { impl_->proxy.stop(); }

int Gateway::port() const { return impl_->proxy.port(); }

} // namespace excubitor::intrusion
