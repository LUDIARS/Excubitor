// Stage 4a: the HTTP/1.1 front of excubitor-backend.exe on 17332. A request the C++ side answers
// itself (`local`, whole or as a stream) is answered here; every other request goes unchanged to the Node backend on its
// internal loopback port, and the answer comes back as it arrives (SSE and long downloads stream,
// nothing is buffered whole). Request headers keep Host / Origin / Cookie etc. as they came, so the
// Node guards see the browser's request; hop-by-hop headers are dropped on both legs.
//
// One thread per client connection (the backend has few clients: the WebUI, MCP, the CLIs), each
// request on its own upstream connection. Limits: request head `header_bytes` (431), request body
// `body_bytes` (413), `max_connections` (more are closed unread), the request read `read_timeout`
// (idle keep-alive included). The upstream answer has no deadline: Node keeps its own timeouts and
// SSE streams stay open.
#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::backend {

using HeaderList = std::vector<std::pair<std::string, std::string>>;

struct LocalRequest {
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
    std::string content_type = "application/json";
    std::string body;
    /** Extra response headers. `Cache-Control: no-store` is sent unless one of them replaces it. */
    HeaderList headers;
    /** Set: the head goes out at once and this writes the body (`body` is ignored; HEAD never calls it). */
    std::function<void(StreamWriter&)> stream;
    /** Runs after the answer went out whole (true) or could not be sent (false). */
    std::function<void(bool sent)> after;
    /** Set: no answer of its own; the request goes on to the Node backend with these headers in place of its own of that name. */
    std::optional<HeaderList> relay_with;
};

/** A server certificate and its key. */
class TlsIdentity;
/** From two PEM files. Throws std::runtime_error when they cannot be read or do not belong together. */
std::shared_ptr<TlsIdentity> load_tls_identity(const std::string& certificate_file, const std::string& key_file);

struct RelayOptions {
    /** An address, or a name for one. */
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    /** The Node backend's port (read per request: 0 = not running yet, the answer is 502). */
    std::function<std::uint16_t()> upstream_port;
    /** Requests answered by C++ (nullopt = relay). */
    std::function<std::optional<LocalResponse>(const LocalRequest&)> local;
    /** Set: clients speak HTTPS. */
    std::shared_ptr<TlsIdentity> tls;
    std::size_t max_connections = 256;
    std::size_t header_bytes = 64 * 1024;
    std::size_t body_bytes = 64 * 1024 * 1024;
    /** Less than body_bytes for some paths; unset, the same for all. */
    std::function<std::size_t(const std::string& path)> body_limit;
    std::chrono::milliseconds read_timeout{65000};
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
