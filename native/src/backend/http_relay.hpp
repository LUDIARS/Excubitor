// Domain: http-api
// Local HTTP server. No forwarding destination.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace excubitor::backend {

struct LocalRequest {
    std::string method;
    std::string target;
    std::string path;
    // Only browser boundary metadata. Never copy bearer tokens or cookies here.
    std::optional<std::string> host{}, origin{}, fetch_site{};
    bool ambiguous = false;
    bool has_body = false, json_media = false;
    bool proxied = false;
    std::string_view daily_body{}; // Borrowed only during synchronous local PUT handling.
    bool verified_loopback = false;
    std::string_view compute_body{}; // Borrowed for synchronous target PUT or job POST only.
    std::uint16_t listener_port{}; // From the socket, never a client header.
    std::string_view restore_body{}; // Borrowed only during a local restore step.
};

struct LocalResponse {
    int status = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::string body;
};

// A borrowed assertion is valid only during this call. No approval here may
// replace the upstream application's own authentication and authorization.
using AccessGuard = std::function<std::optional<LocalResponse>(const LocalRequest&, std::string_view)>;

struct RelayOptions {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;

    /** Requests answered by C++ (nullopt = unhandled). */
    std::function<std::optional<LocalResponse>(const LocalRequest&)> local;
    AccessGuard access_guard{};
    // Optional local reads, evaluated only after the normal browser and Access checks.
    std::function<std::optional<LocalResponse>(const LocalRequest&)> monitor_read{};
    // Only a loopback listener with no upstream or public policy can dispatch.
    // Body and attribution are borrowed for one synchronous call.
    std::function<LocalResponse(const LocalRequest&,std::string_view,std::optional<std::string>)> isolated_control{};
    // Only on a verified loopback listener. Borrow credentials and body for this call only.
    std::function<LocalResponse(const LocalRequest&,std::string_view,std::string_view)> settings{};
    std::size_t max_connections = 256;
    std::size_t header_bytes = 64 * 1024;
    std::size_t body_bytes = 64 * 1024 * 1024;
    std::chrono::milliseconds read_timeout{65000};
    // Dedicated loopback only, after browser and Access checks. Borrow the
    // body only during dispatch. Never forward an isolated MCP request.
    std::function<LocalResponse(const LocalRequest&,std::string_view,bool)> isolated_mcp{};
};

class RelayServer {
public:
    explicit RelayServer(RelayOptions options);
    ~RelayServer();
    RelayServer(const RelayServer&) = delete;
    RelayServer& operator=(const RelayServer&) = delete;

    /** Binds and listens; returns the bound port. Throws std::runtime_error (bad host, port in use). */
    std::uint16_t listen();
    /** Accepts on a background thread; returns at once. */
    void start();
    /** Stops accepting, closes every connection and joins the threads. */
    void stop();
    [[nodiscard]] std::size_t open_connections() const;

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

/** True for the hop-by-hop headers a proxy does not forward (RFC 9110 §7.6.1, plus Proxy-*). */
bool is_hop_by_hop_header(std::string_view name);

} // namespace excubitor::backend
