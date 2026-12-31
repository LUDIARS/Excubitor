// Domain: http-api
// Local HTTP server. No forwarding destination.
//
// A request that `routes_take` names goes to `routes` with its headers and body: the HTTP API of backend/api_router and
// the built page. Every other one goes to the scoped handlers (`local` and what follows it), which never see
// credentials; what they leave goes to `routes` as well. What nobody takes is 501.
//
// One thread per client connection (the backend has few clients: the WebUI, MCP, the CLIs). Limits: request
// head `header_bytes` (431), body `body_bytes` (413), `max_connections` (one more gets 503, over TLS nothing),
// reading a request `read_timeout` (idle keep-alive included). A streamed answer has no deadline.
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

using HeaderList = std::vector<std::pair<std::string, std::string>>;

/** The body of a streamed answer (SSE). The handler runs on the connection's thread and returns to end it. */
class StreamWriter {
public:
    virtual ~StreamWriter() = default;
    /** Sends one piece now; false once the client is gone or the server stops. */
    virtual bool write(std::string_view piece) = 0;
    /** False once the client is gone or the server stops. A handler that waits asks this at least once a second. */
    [[nodiscard]] virtual bool open() = 0;
};

struct LocalResponse {
    int status = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::string body;
    /** Extra response headers. Each replaces the one this server sends by itself (Cache-Control, Content-Security-Policy). */
    HeaderList headers{};
    /** Set: the head goes out at once and this writes the body (`body` is ignored; HEAD never calls it). */
    std::function<void(StreamWriter&)> stream{};
    /** Runs after the answer went out whole (true) or could not be sent (false). */
    std::function<void(bool sent)> after{};
};

/** A whole request, for `routes` only: it carries what the client sent, credentials included. */
struct HttpRequest {
    std::string method;
    /** As on the request line ("/a/b?x=1"). */
    std::string target;
    /** target up to '?'. */
    std::string path;
    /** After '?', or empty. */
    std::string query;
    HeaderList headers;
    std::string body;
    std::string remote_address;
    /** The client's own connection was TLS. */
    bool https = false;
    /** False once the client is gone or the server stops; asked by a handler that waits long. May be empty. */
    std::function<bool()> connected;

    /** The first value of `name` (case-insensitive), as Hono's c.req.header(name). */
    [[nodiscard]] std::optional<std::string> header(std::string_view name) const;
};

/** A server certificate and its key. */
class TlsIdentity;
/** From two PEM files. Throws std::runtime_error when they cannot be read or do not belong together. */
std::shared_ptr<TlsIdentity> load_tls_identity(const std::string& certificate_file, const std::string& key_file);

// A borrowed assertion is valid only during this call. No approval here may
// replace the upstream application's own authentication and authorization.
using AccessGuard = std::function<std::optional<LocalResponse>(const LocalRequest&, std::string_view)>;

struct RelayOptions {
    /** An address, or a name for one. */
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
    /** The requests named by `routes_take`, and those none of the above took, whole. nullopt = 501. */
    std::function<std::optional<LocalResponse>(const HttpRequest&)> routes{};
    /** True for a request that `routes` answers although a handler above would. Asked after the browser boundary
     *  of backend/browser_guard, which it never replaces. */
    std::function<bool(const std::string& method, const std::string& path)> routes_take{};
    /** Less than body_bytes for some paths; unset, the same for all. */
    std::function<std::size_t(const std::string& path)> body_limit{};
    /** Set: clients speak HTTPS. */
    std::shared_ptr<TlsIdentity> tls{};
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
