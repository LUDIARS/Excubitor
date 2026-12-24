// Domain: shared-primitives
// An HTTP/1.1 listener on 127.0.0.1 that passes requests on to servers it is told, body and answer flowing as they come, WebSockets
// included. What a request may do is decided by its owner (`decide`): the public entrance (intrusion/gateway) and the viewer
// worker (viewer/worker). One thread; the owner's functions run on it and must not wait.
#pragma once

#include "common/http_head.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

namespace excubitor {

struct ProxyOrigin {
    bool tls = false;
    std::string host;
    std::uint16_t port = 0;
};

struct ProxyRequest {
    std::string method;
    /** As on the request line ("/a?x=1"). */
    std::string target;
    HttpHead head;
    /** Asks for another protocol; an answer other than a ProxyForward ends the connection. */
    bool upgrade = false;
};

/** An answer of the listener's own. */
struct ProxyAnswer {
    int status = 200;
    /** Without a length, a date and what is about the connection. */
    HeaderFields headers;
    std::string body;
    /** Ends the connection after it. */
    bool close = false;
};

/** An answer that is read whole and changed before it goes on. */
struct ProxyTransform {
    std::size_t limit = 0;
    std::function<std::string(std::string body, HttpHead& head)> apply;
    /** Instead of a body over the limit. */
    ProxyAnswer too_long;
};

struct ProxyForward {
    ProxyOrigin origin;
    std::string target;
    /** As it goes to the origin; `connection` and the body's framing are seen to. */
    HttpHead head;
    /** Sees the origin's status and may change the head on its way back. May be empty. */
    std::function<std::optional<ProxyTransform>(int status, HttpHead& head)> on_answer;
    /** When the origin cannot be reached or gives no answer. */
    ProxyAnswer unreachable;
};

/** The connection is closed without a word. */
struct ProxyDrop {};

using ProxyDecision = std::variant<ProxyDrop, ProxyAnswer, ProxyForward>;

struct ReverseProxyOptions {
    /** 0: any free one (tests). */
    int port = 0;
    /** Named in the error when the port cannot be opened. */
    std::string name;
    std::function<ProxyDecision(ProxyRequest request)> decide;
    std::chrono::seconds header_time{15};
    /** For the whole request. */
    std::chrono::seconds request_time{60};
    /** While nothing moves to or from the origin. */
    std::chrono::seconds idle{60};
    /** From the request to the head of its answer, or to the end of one that is changed. Unset: only `idle` counts. */
    std::optional<std::chrono::seconds> answer_time = std::nullopt;
    /** Told what was thrown while a connection was served (by `decide` too): that connection ends, the listener goes on. May be empty. */
    std::function<void(const std::string& message)> on_failure = {};
};

class ReverseProxy {
public:
    explicit ReverseProxy(ReverseProxyOptions options);
    ~ReverseProxy();
    ReverseProxy(const ReverseProxy&) = delete;
    ReverseProxy& operator=(const ReverseProxy&) = delete;

    /** Throws std::runtime_error when the port cannot be opened. */
    void start();
    /** Ends every connection that is open now; may be called from `decide`. */
    void close_connections();
    void stop();
    [[nodiscard]] int port() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

/** An answer that only has a status; the connection ends with it. */
ProxyAnswer bare_answer(int status);

} // namespace excubitor
