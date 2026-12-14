// Stage 4a: the HTTP/1.1 front of excubitor-backend.exe on 17332. A request the C++ side answers
// itself (`local`) is answered here; every other request goes unchanged to the Node backend on its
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

struct LocalRequest {
    std::string method;
    std::string target;
    std::string path;
};

struct LocalResponse {
    int status = 200;
    std::string content_type = "application/json; charset=utf-8";
    std::string body;
};

struct RelayOptions {
    std::string host = "127.0.0.1";
    std::uint16_t port = 0;
    /** The Node backend's port (read per request: 0 = not running yet, the answer is 502). */
    std::function<std::uint16_t()> upstream_port;
    /** Requests answered by C++ (nullopt = relay). */
    std::function<std::optional<LocalResponse>(const LocalRequest&)> local;
    std::size_t max_connections = 256;
    std::size_t header_bytes = 64 * 1024;
    std::size_t body_bytes = 64 * 1024 * 1024;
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
