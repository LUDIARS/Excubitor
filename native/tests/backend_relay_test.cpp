// Domain: http-api
#include "lapilli/test/check.hpp"

#include "backend/health_cache.hpp"
#include "backend/http_relay.hpp"
#include "common/env.hpp"

#include <lapilli/http/server.hpp>
#include <lapilli/json.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read_until.hpp>
#include <boost/asio/streambuf.hpp>
#include <boost/asio/write.hpp>

#include <atomic>
#include <cctype>
#include <chrono>
#include <future>
#include <string>
#include <thread>

namespace be = excubitor::backend;
namespace asio = boost::asio;
using tcp = asio::ip::tcp;
using lapilli::Json;

namespace {

/** Sends raw bytes and reads until the server closes (or `until` appears). */
std::string raw_exchange(std::uint16_t port, const std::string& raw, const std::string& until = "") {
    asio::io_context io;
    tcp::socket socket(io);
    socket.connect(tcp::endpoint(asio::ip::make_address_v4("127.0.0.1"), port));
    asio::write(socket, asio::buffer(raw));
    std::string out;
    char buffer[4096];
    boost::system::error_code ec;
    for (;;) {
        const std::size_t n = socket.read_some(asio::buffer(buffer), ec);
        out.append(buffer, n);
        if (ec) break;
        if (!until.empty() && out.find(until) != std::string::npos) break;
    }
    return out;
}

std::string body_of(const std::string& response) {
    const auto at = response.find("\r\n\r\n");
    return at == std::string::npos ? "" : response.substr(at + 4);
}

struct Relay {
    be::RelayServer server;
    std::uint16_t port = 0;
    explicit Relay(be::RelayOptions options) : server(std::move(options)) {
        port = server.listen();
        server.start();
    }
};
be::RelayOptions local_only() {
    be::RelayOptions options;
    options.local = [](const be::LocalRequest& request) -> std::optional<be::LocalResponse> {
        if (request.path != "/health") return std::nullopt;
        be::LocalResponse response;
        response.body = R"({"ok":true})";
        return response;
    };
    return options;
}

} // namespace

LAPILLI_TEST("relay: hop-by-hop names") {
    LAPILLI_CHECK(be::is_hop_by_hop_header("Transfer-Encoding"));
    LAPILLI_CHECK(be::is_hop_by_hop_header("connection"));
    LAPILLI_CHECK(!be::is_hop_by_hop_header("Host"));
    LAPILLI_CHECK(!be::is_hop_by_hop_header("Cookie"));
}

LAPILLI_TEST("relay: local GET and HEAD share a connection without a HEAD body") {
    Relay relay(local_only());
    auto answer = raw_exchange(relay.port,
        "GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n"
        "HEAD /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    LAPILLI_CHECK(answer.starts_with("HTTP/1.1 200"));
    auto remainder = body_of(answer);
    LAPILLI_CHECK(remainder.starts_with("{\"ok\":true}HTTP/1.1 200"));
    LAPILLI_CHECK(body_of(remainder).empty());
}

LAPILLI_TEST("relay: no implicit upstream including event streams") {
    Relay relay(local_only());
    auto response = raw_exchange(relay.port,
        "GET /events HTTP/1.1\r\nHost: localhost\r\nAccept: text/event-stream\r\nConnection: close\r\n\r\n");
    LAPILLI_CHECK(response.starts_with("HTTP/1.1 501"));
    LAPILLI_CHECK(lapilli::json::parse(body_of(response)).at("error") == "not_implemented");
}

LAPILLI_TEST("relay: only scoped local dispatch receives request data") {
    auto options = local_only();
    options.local = [](const be::LocalRequest& r) -> std::optional<be::LocalResponse> {
        if (r.method != "POST" || r.target != "/api/v1/aws-compute/jobs" || !r.verified_loopback ||
            r.host != "localhost" || !r.json_media || r.compute_body != "{}" || !r.daily_body.empty()) return {};
        return be::LocalResponse{201, "application/json", "{}"};
    };
    Relay relay(options);
    auto response = raw_exchange(relay.port,
        "POST /api/v1/aws-compute/jobs HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n"
        "Content-Length: 2\r\nConnection: close\r\n\r\n{}");
    LAPILLI_CHECK(response.starts_with("HTTP/1.1 201"));
}

LAPILLI_TEST("relay: this machine's own screen may ask for an operation where one is answered; another site's page and a peer may not") {
    auto options = local_only();
    int asked = 0;
    options.routes = [&asked](const be::HttpRequest&) -> std::optional<be::LocalResponse> {
        ++asked;
        return be::LocalResponse{202, "application/json", "{}"};
    };
    options.routes_take = [](const std::string& method, const std::string&) { return method == "POST"; };
    Relay relay(options);
    const auto send = [&](const std::string& path, const std::string& headers = "") {
        return raw_exchange(relay.port, "POST " + path + " HTTP/1.1\r\nHost: localhost:" + std::to_string(relay.port) + "\r\nContent-Type: application/json\r\n" + headers +
                                            "Content-Length: 2\r\nConnection: close\r\n\r\n{}");
    };
    LAPILLI_CHECK(send("/api/v1/operations").starts_with("HTTP/1.1 202"));
    LAPILLI_CHECK(send("/api/v1/peers/p1/operations").starts_with("HTTP/1.1 202"));
    LAPILLI_CHECK_EQ(asked, 2);
    LAPILLI_CHECK(send("/api/v1/operations", "Origin: https://evil.example\r\n").starts_with("HTTP/1.1 403"));
    LAPILLI_CHECK(send("/api/v1/operations", "Sec-Fetch-Site: cross-site\r\n").starts_with("HTTP/1.1 403"));
    LAPILLI_CHECK(send("/api/v1/operations", "X-Forwarded-For: 192.0.2.1\r\n").starts_with("HTTP/1.1 403"));
    LAPILLI_CHECK(send("/api/v1/federation/operations").starts_with("HTTP/1.1 403"));
    LAPILLI_CHECK_EQ(asked, 2);
}

LAPILLI_TEST("relay: reject forwarded operations and credential stripping before dispatch") {
    Relay relay(local_only());
    auto send = [&](std::string request) {
        return raw_exchange(relay.port, request + "\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    };
    LAPILLI_CHECK(send("POST /api/v1/operations HTTP/1.1").starts_with("HTTP/1.1 403"));
    LAPILLI_CHECK(send("GET /health HTTP/1.1\r\nConnection: Authorization").starts_with("HTTP/1.1 400"));
    auto hidden = send("GET /health HTTP/1.1\r\nX-Excubitor-Native-Token: private");
    LAPILLI_CHECK(hidden.starts_with("HTTP/1.1 404"));
    LAPILLI_CHECK(hidden.find("private") == std::string::npos);
}

LAPILLI_TEST("relay: oversized headers and bodies rejected at parser") {
    auto options = local_only();
    options.header_bytes = 200;
    options.body_bytes = 4;
    Relay relay(options);
    auto large = raw_exchange(relay.port,"GET /health HTTP/1.1\r\nHost: localhost\r\nX-Long: " +
        std::string(1024, 'x') + "\r\nConnection: close\r\n\r\n");
    LAPILLI_CHECK(large.starts_with("HTTP/1.1 431"));
    auto body = raw_exchange(relay.port,
        "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 5\r\nConnection: close\r\n\r\n12345");
    LAPILLI_CHECK(body.starts_with("HTTP/1.1 413"));
}

LAPILLI_TEST("health cache: native identity and safe flags require no child") {
    be::BootInfo boot{false,true,true,"1.2.3","demo"};
    be::HealthCache health(42, "fixture", boot, "2026-01-01T00:00:00Z");
    const auto body = lapilli::json::parse(health.answer());
    LAPILLI_CHECK(body.at("ok") == true && body.at("service") == "excubitor");
    LAPILLI_CHECK(body.at("pid") == 42 && body.at("instance_token") == "fixture");
    LAPILLI_CHECK(body.at("safe_mode") == true && body.at("log_safe_mode") == true);
}
