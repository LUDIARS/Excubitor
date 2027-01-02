// Domain: local-control
// A plain HTTP/1.1 GET to 127.0.0.1 for the supervisor's own probes of the Excubitor backend
// (`/health`), standing in for Node's fetch(url, { signal: AbortSignal.timeout(...) }). Loopback
// only, no TLS, no redirects; the whole exchange has one deadline and the body a size cap. The
// response may be Content-Length, chunked or closed by the server.
#pragma once

#include <chrono>
#include <cstddef>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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

/**
 * The same exchange with another method, extra request headers and a body (Content-Length is sent
 * for every method other than GET / HEAD). Excubitor-backend.exe tells its Node child things this way.
 */
std::optional<LoopbackResponse> loopback_request(int port, const std::string& method, const std::string& path,
                                                 const std::vector<std::pair<std::string, std::string>>& headers,
                                                 std::chrono::milliseconds timeout, LoopbackFailure* failure = nullptr,
                                                 std::size_t max_body = 1u << 20, const std::string& body = {});

enum class HttpProgress { complete, incomplete, malformed };
/** What the bytes read so far make: `at_eof` once the server closed. For other transports (docker_engine). */
HttpProgress read_http_response(const std::string& raw, std::size_t max_body, bool at_eof, LoopbackResponse& out,
                                std::string* why = nullptr);

/** Parses one whole HTTP/1.1 response (the bytes read until the server closed). nullopt when malformed. */
std::optional<LoopbackResponse> parse_http_response(const std::string& raw, std::size_t max_body, std::string* why = nullptr);

/** probeTcp: a TCP connection to 127.0.0.1:<port> opens within `timeout`. */
bool loopback_tcp_connect(int port, std::chrono::milliseconds timeout);

} // namespace excubitor::supervisor
