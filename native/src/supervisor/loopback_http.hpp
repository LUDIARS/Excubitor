// A plain HTTP/1.1 GET to 127.0.0.1 for the supervisor's own probes of the Excubitor backend
// (`/health`), standing in for Node's fetch(url, { signal: AbortSignal.timeout(...) }). Loopback
// only, no TLS, no redirects; the whole exchange has one deadline and the body a size cap. The
// response may be Content-Length, chunked or closed by the server.
#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>

namespace excubitor::supervisor {

struct LoopbackResponse {
    int status = 0;
    std::string body;

    [[nodiscard]] bool ok() const noexcept { return status >= 200 && status <= 299; }
};

/** The failure of one GET (connection refused, timeout, malformed response, too large). */
struct LoopbackFailure {
    std::string message;
};

/**
 * GET http://127.0.0.1:<port><path>. Returns the response, or nullopt with `failure` (optional)
 * describing why there was none.
 */
std::optional<LoopbackResponse> loopback_get(int port, const std::string& path, std::chrono::milliseconds timeout,
                                             LoopbackFailure* failure = nullptr, std::size_t max_body = 1u << 20);

/** Parses one whole HTTP/1.1 response (the bytes read until the server closed). nullopt when malformed. */
std::optional<LoopbackResponse> parse_http_response(const std::string& raw, std::size_t max_body, std::string* why = nullptr);

/** probeTcp: a TCP connection to 127.0.0.1:<port> opens within `timeout`. */
bool loopback_tcp_connect(int port, std::chrono::milliseconds timeout);

} // namespace excubitor::supervisor
