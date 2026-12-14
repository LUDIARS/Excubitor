// Stage 4a: excubitor-backend.exe's parts. The relay in front of the Node backend (requests and
// bodies pass unchanged with Host kept, hop-by-hop headers dropped, keep-alive, a streamed SSE answer
// arrives before the upstream finishes, 502 without an upstream, 431), /health from the cache, and
// the Node child (exit code, environment overrides).
#include "lapilli/test/check.hpp"

#include "backend/health_cache.hpp"
#include "backend/http_relay.hpp"
#include "backend/node_child.hpp"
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

/** An upstream that answers with what it received. */
struct EchoUpstream {
    lapilli::http::Server server;
    std::uint16_t port = 0;
    EchoUpstream()
        : server({}, lapilli::http::synchronous([](const lapilli::http::ServerRequest& request) {
              Json headers = Json::object();
              for (const auto& [name, value] : request.headers) {
                  std::string key = name;
                  for (auto& c : key) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                  headers[key] = value;
              }
              return lapilli::http::ServerResponse::json(
                  201, lapilli::json::stringify(Json{{"method", request.method}, {"target", request.target}, {"body", request.body},
                                                     {"headers", headers}}));
          })) {
        port = server.listen();
        server.start();
    }
    ~EchoUpstream() {
        server.stop();
        server.wait();
    }
};

struct Relay {
    be::RelayServer server;
    std::uint16_t port = 0;
    explicit Relay(be::RelayOptions options) : server(std::move(options)) {
        port = server.listen();
        server.start();
    }
};

be::RelayOptions relay_to(std::uint16_t upstream) {
    be::RelayOptions options;
    options.upstream_port = [upstream] { return upstream; };
    options.local = [](const be::LocalRequest& request) -> std::optional<be::LocalResponse> {
        if (request.path != "/health") return std::nullopt;
        be::LocalResponse response;
        response.body = R"({"ok":true})";
        return response;
    };
    return options;
}

} // namespace

LAPILLI_TEST("relay: method, target, body and Host pass unchanged; hop-by-hop headers do not") {
    EchoUpstream upstream;
    Relay relay(relay_to(upstream.port));
    const std::string response =
        raw_exchange(relay.port,
                 "POST /api/v1/x?y=1 HTTP/1.1\r\nHost: localhost:17332\r\nOrigin: http://localhost:17332\r\n"
                 "Connection: close, X-Hop\r\nX-Hop: drop\r\nKeep-Alive: timeout=5\r\nX-Keep: yes\r\nContent-Length: 5\r\n\r\nhello");
    LAPILLI_CHECK(response.rfind("HTTP/1.1 201", 0) == 0);
    const Json echo = lapilli::json::parse(body_of(response));
    LAPILLI_CHECK_EQ(echo["method"], Json("POST"));
    LAPILLI_CHECK_EQ(echo["target"], Json("/api/v1/x?y=1"));
    LAPILLI_CHECK_EQ(echo["body"], Json("hello"));
    LAPILLI_CHECK_EQ(echo["headers"]["host"], Json("localhost:17332"));
    LAPILLI_CHECK_EQ(echo["headers"]["origin"], Json("http://localhost:17332"));
    LAPILLI_CHECK_EQ(echo["headers"]["x-keep"], Json("yes"));
    LAPILLI_CHECK(!echo["headers"].contains("x-hop"));
    LAPILLI_CHECK(!echo["headers"].contains("keep-alive"));
}

LAPILLI_TEST("relay: two requests on one kept-alive connection; /health is answered locally") {
    EchoUpstream upstream;
    Relay relay(relay_to(upstream.port));
    const std::string response = raw_exchange(relay.port,
                                          "GET /a HTTP/1.1\r\nHost: h\r\n\r\n"
                                          "GET /health HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n");
    const auto second = response.find("HTTP/1.1 200");
    LAPILLI_CHECK(response.rfind("HTTP/1.1 201", 0) == 0);
    LAPILLI_CHECK(second != std::string::npos);
    LAPILLI_CHECK(response.substr(second).find(R"({"ok":true})") != std::string::npos);
    const std::string head = raw_exchange(relay.port, "HEAD /health HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n");
    LAPILLI_CHECK(head.find("Content-Length: 11") != std::string::npos);
    LAPILLI_CHECK(body_of(head).empty());
}

LAPILLI_TEST("relay: an SSE answer streams before the upstream has finished") {
    asio::io_context io;
    tcp::acceptor acceptor(io, tcp::endpoint(asio::ip::make_address_v4("127.0.0.1"), 0));
    const auto upstream_port = acceptor.local_endpoint().port();
    std::promise<void> release;
    auto released = release.get_future();
    std::thread upstream([&] {
        tcp::socket socket(io);
        acceptor.accept(socket);
        asio::streambuf request;
        asio::read_until(socket, request, "\r\n\r\n");
        // Head, then each chunk in its own write a moment later, as Node sends an event stream.
        asio::write(socket, asio::buffer(std::string("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nTransfer-Encoding: chunked\r\n\r\n")));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        asio::write(socket, asio::buffer(std::string("b\r\n")));
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        asio::write(socket, asio::buffer(std::string("data: one\n\n\r\n")));
        released.wait();
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        asio::write(socket, asio::buffer(std::string("b\r\ndata: two\n\n\r\n")));
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        asio::write(socket, asio::buffer(std::string("0\r\n\r\n")));
    });
    Relay relay(relay_to(upstream_port));
    asio::io_context client_io;
    tcp::socket client(client_io);
    client.connect(tcp::endpoint(asio::ip::make_address_v4("127.0.0.1"), relay.port));
    asio::write(client, asio::buffer(std::string("GET /logs HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n")));
    std::string got;
    char buffer[1024];
    while (got.find("data: one") == std::string::npos) {
        const std::size_t n = client.read_some(asio::buffer(buffer));
        got.append(buffer, n);
    }
    LAPILLI_CHECK(got.find("data: two") == std::string::npos);
    LAPILLI_CHECK(got.find("text/event-stream") != std::string::npos);
    release.set_value();
    boost::system::error_code ec;
    for (;;) {
        const std::size_t n = client.read_some(asio::buffer(buffer), ec);
        got.append(buffer, n);
        if (ec) break;
    }
    upstream.join();
    LAPILLI_CHECK(got.find("data: two") != std::string::npos);
    // Exactly one terminating chunk, at the very end.
    LAPILLI_CHECK(got.size() >= 5 && got.compare(got.size() - 5, 5, "0\r\n\r\n") == 0);
    LAPILLI_CHECK_EQ(got.find("\r\n0\r\n"), got.size() - 7);
}

LAPILLI_TEST("relay: 502 without an upstream, 431 for an oversized head") {
    be::RelayOptions none = relay_to(0);
    Relay relay(none);
    const std::string down = raw_exchange(relay.port, "GET /api HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n");
    LAPILLI_CHECK(down.rfind("HTTP/1.1 502", 0) == 0);
    LAPILLI_CHECK(body_of(down).find("node_backend_unavailable") != std::string::npos);
    const auto unused = be::pick_free_loopback_port();
    Relay refused(relay_to(unused));
    LAPILLI_CHECK(raw_exchange(refused.port, "GET /api HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n").rfind("HTTP/1.1 502", 0) == 0);
    be::RelayOptions small = relay_to(0);
    small.header_bytes = 256;
    Relay limited(small);
    const std::string big = raw_exchange(limited.port, "GET / HTTP/1.1\r\nHost: h\r\nX-Big: " + std::string(1024, 'a') + "\r\n\r\n");
    LAPILLI_CHECK(big.rfind("HTTP/1.1 431", 0) == 0);
}

LAPILLI_TEST("relay: hop-by-hop names") {
    LAPILLI_CHECK(be::is_hop_by_hop_header("Transfer-Encoding"));
    LAPILLI_CHECK(be::is_hop_by_hop_header("connection"));
    LAPILLI_CHECK(!be::is_hop_by_hop_header("Host"));
    LAPILLI_CHECK(!be::is_hop_by_hop_header("Cookie"));
}

LAPILLI_TEST("health cache: 503 until Node answers, then its body with this pid and token; 503 after three failures") {
    be::HealthCache cache(42, std::string("tok"));
    auto answer = cache.answer();
    LAPILLI_CHECK_EQ(answer.status, 503);
    LAPILLI_CHECK_EQ(lapilli::json::parse(answer.body)["error"], Json("node_backend_not_ready"));
    cache.record(Json{{"ok", true}, {"service", "excubitor"}, {"pid", 7}, {"instance_token", "tok"}, {"version", "1.4"}}, 7);
    answer = cache.answer();
    LAPILLI_CHECK_EQ(answer.status, 200);
    const Json body = lapilli::json::parse(answer.body);
    LAPILLI_CHECK_EQ(body["pid"], Json(42));
    LAPILLI_CHECK_EQ(body["node_pid"], Json(7));
    LAPILLI_CHECK_EQ(body["instance_token"], Json("tok"));
    LAPILLI_CHECK_EQ(body["version"], Json("1.4"));
    cache.record(std::nullopt, 7);
    cache.record(std::nullopt, 7);
    LAPILLI_CHECK_EQ(cache.answer().status, 200);
    cache.record(std::nullopt, 7);
    LAPILLI_CHECK_EQ(cache.answer().status, 503);
}

LAPILLI_TEST("node child: exit code and environment overrides") {
    be::NodeChild child;
#ifdef _WIN32
    const std::string shell = excubitor::env::get("ComSpec").value_or("C:\\Windows\\System32\\cmd.exe");
    child.start({shell, {"/d", "/c", "exit %EXCUBITOR_TEST_CODE%"}, "", {{"EXCUBITOR_TEST_CODE", "7"}}});
#else
    child.start({"/bin/sh", {"-c", "exit $EXCUBITOR_TEST_CODE"}, "", {{"EXCUBITOR_TEST_CODE", "7"}}});
#endif
    LAPILLI_CHECK(child.pid() > 0);
    LAPILLI_CHECK_EQ(child.wait(), 7);
    LAPILLI_CHECK(be::pick_free_loopback_port() > 0);
}
