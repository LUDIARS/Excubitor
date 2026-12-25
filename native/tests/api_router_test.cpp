// Domain: http-api
// Stage 5a-4: the routes excubitor-backend.exe answers itself. Pattern matching, the guard in front
// (Host / Origin, Access, application/json), the request id and log lines, errors, a streamed answer
// through the real relay, and /api/v1/system and /api/v1/topology.
#include "lapilli/test/check.hpp"

#include "backend/api_router.hpp"
#include "backend/http_relay.hpp"
#include "backend/system_routes.hpp"
#include "support/test_support.hpp"

#include <lapilli/json.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace be = excubitor::backend;
namespace asio = boost::asio;
using excubitor::test::FakeEnv;
using lapilli::Json;

namespace {

struct Lines {
    std::vector<std::pair<int, std::string>> items;
    std::vector<Json> fields;
};

be::ApiRouterOptions options_with(Lines& lines) {
    be::ApiRouterOptions options;
    options.log = [&lines](int level, const std::string& message, const Json& fields) {
        lines.items.emplace_back(level, message);
        lines.fields.push_back(fields);
    };
    options.new_id = [] { return std::string("id-1"); };
    options.now_ms = [] { return 1000LL; };
    return options;
}

be::LocalRequest request_of(const std::string& method, const std::string& target, be::HeaderList headers = {}, std::string body = {}) {
    be::LocalRequest request;
    request.method = method;
    request.target = target;
    request.path = target.substr(0, target.find('?'));
    if (request.path.size() < target.size()) request.query = target.substr(request.path.size() + 1);
    request.headers = std::move(headers);
    if (!request.header("host")) request.headers.emplace_back("Host", "localhost:17332");
    request.body = std::move(body);
    return request;
}

std::string header_of(const be::LocalResponse& response, const std::string& name) {
    for (const auto& [key, value] : response.headers) {
        if (key == name) return value;
    }
    return {};
}

} // namespace

LAPILLI_TEST("router: patterns, decoded parameters, HEAD on GET, first match, nothing for the rest") {
    Lines lines;
    be::ApiRouter router(options_with(lines));
    router.add("GET", "/api/v1/services/special", [](const be::ApiRequest&) { return be::json_response("special"); });
    router.add("GET", "/api/v1/services/:code/logs", [](const be::ApiRequest& request) {
        return be::json_response(Json{{"code", request.param("code")}, {"limit", request.query_value("limit").value_or("none")}});
    });
    router.add("ALL", "/viewer/*", [](const be::ApiRequest&) { return be::json_response("viewer", 404); });
    LAPILLI_CHECK_EQ(router.handle(request_of("GET", "/api/v1/services/a%20b/logs?limit=5&x=1"))->body,
                     std::string(R"({"code":"a b","limit":"5"})"));
    LAPILLI_CHECK_EQ(router.handle(request_of("GET", "/api/v1/services/special"))->body, std::string(R"("special")"));
    LAPILLI_CHECK_EQ(router.handle(request_of("HEAD", "/api/v1/services/special"))->status, 200);
    LAPILLI_CHECK_EQ(router.handle(request_of("DELETE", "/viewer/a/b"))->status, 404);
    LAPILLI_CHECK(!router.handle(request_of("GET", "/api/v1/services//logs")));
    LAPILLI_CHECK(!router.handle(request_of("GET", "/api/v1/services/a/logs/recent")));
    LAPILLI_CHECK(!router.handle(request_of("GET", "/api/v1/services/a")));
    LAPILLI_CHECK(!router.handle(request_of("POST", "/api/v1/services/special")));
}

LAPILLI_TEST("router: the guard refuses foreign hosts and origins, and bodies that are not JSON") {
    Lines lines;
    be::ApiRouterOptions options = options_with(lines);
    options.allowlist = excubitor::security::parse_browser_allowlist("https://ex.example.com").allowlist;
    options.verify_access = [](const std::string& token) { return token == "valid"; };
    be::ApiRouter router(options);
    const auto ok = [](const be::ApiRequest&) { return be::json_response(Json{{"ok", true}}); };
    router.add("ALL", "/api/x", ok);
    router.add("ALL", "/open", ok);
    const auto status = [&router](const std::string& method, be::HeaderList headers) {
        return router.handle(request_of(method, "/api/x", std::move(headers)))->status;
    };
    LAPILLI_CHECK_EQ(status("GET", {}), 200);
    LAPILLI_CHECK_EQ(status("GET", {{"Host", "attacker.invalid"}}), 403);
    LAPILLI_CHECK_EQ(status("GET", {{"Origin", "https://attacker.invalid"}}), 403);
    LAPILLI_CHECK_EQ(status("GET", {{"Sec-Fetch-Site", "cross-site"}}), 403);
    LAPILLI_CHECK_EQ(status("POST", {{"Content-Type", "text/plain"}}), 415);
    LAPILLI_CHECK_EQ(status("POST", {}), 415);
    LAPILLI_CHECK_EQ(status("POST", {{"Content-Type", "Application/JSON; charset=utf-8"}}), 200);
    LAPILLI_CHECK_EQ(status("GET", {{"Host", "ex.example.com"}}), 401);
    LAPILLI_CHECK_EQ(status("GET", {{"Host", "ex.example.com"}, {"Cf-Access-Jwt-Assertion", "forged"}}), 401);
    LAPILLI_CHECK_EQ(status("GET", {{"Host", "ex.example.com"}, {"Cf-Access-Jwt-Assertion", "valid"}}), 200);
    LAPILLI_CHECK_EQ(router.handle(request_of("POST", "/open", {{"Host", "attacker.invalid"}}))->status, 200);
}

LAPILLI_TEST("router: the request id, the log lines and an exception as 500") {
    Lines lines;
    be::ApiRouter router(options_with(lines));
    router.add("GET", "/api/fail", [](const be::ApiRequest&) -> be::LocalResponse { throw std::runtime_error("broken"); });
    router.add("GET", "/api/ok", [](const be::ApiRequest&) { return be::json_response(1); });
    const auto failed = router.handle(request_of("GET", "/api/fail?token=abc&q=1"));
    LAPILLI_CHECK_EQ(failed->status, 500);
    LAPILLI_CHECK_EQ(failed->body, std::string(R"({"error":"internal_server_error","message":"broken"})"));
    LAPILLI_CHECK_EQ(header_of(*failed, "x-excubitor-request-id"), std::string("id-1"));
    LAPILLI_CHECK_EQ(lines.items.at(0).second, std::string("request start"));
    LAPILLI_CHECK((lines.items.at(1) == std::pair<int, std::string>(50, "request failed")));
    LAPILLI_CHECK_EQ(lines.fields.at(0)["query"], (Json{{"token", "[redacted]"}, {"q", "1"}}));
    const auto ok = router.handle(request_of("GET", "/api/ok", {{"X-Request-Id", "given"}}));
    LAPILLI_CHECK_EQ(header_of(*ok, "x-excubitor-request-id"), std::string("given"));
    LAPILLI_CHECK((lines.items.at(3) == std::pair<int, std::string>(30, "request complete")));
    LAPILLI_CHECK(lines.fields.at(3)["query"].is_null());
}

LAPILLI_TEST("relay: a streamed answer goes out piece by piece, and the handler learns that the client left") {
    std::atomic<bool> left{false};
    std::promise<void> finished;
    be::RelayOptions options;
    options.local = [&](const be::LocalRequest& request) -> std::optional<be::LocalResponse> {
        be::LocalResponse response;
        if (request.path == "/count") {
            response.headers = {{"X-Extra", "1"}, {"Cache-Control", "no-cache"}};
            response.content_type = "text/event-stream";
            response.stream = [](be::StreamWriter& out) {
                out.write("data: 1\n\n");
                out.write("");
                out.write("data: 2\n\n");
            };
            return response;
        }
        response.stream = [&](be::StreamWriter& out) {
            out.write("data: hello\n\n");
            while (out.open()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
            left = true;
            finished.set_value();
        };
        return response;
    };
    be::RelayServer relay(options);
    const auto port = relay.listen();
    relay.start();
    const auto exchange = [port](const std::string& raw, const std::string& until) {
        asio::io_context io;
        asio::ip::tcp::socket socket(io);
        socket.connect({asio::ip::make_address_v4("127.0.0.1"), port});
        asio::write(socket, asio::buffer(raw));
        std::string out;
        char buffer[4096];
        boost::system::error_code ec;
        while (!ec && (until.empty() || out.find(until) == std::string::npos)) out.append(buffer, socket.read_some(asio::buffer(buffer), ec));
        return out;
    };
    const std::string counted = exchange("GET /count HTTP/1.1\r\nHost: h\r\nConnection: close\r\n\r\n", "");
    LAPILLI_CHECK(counted.find("Transfer-Encoding: chunked") != std::string::npos);
    LAPILLI_CHECK(counted.find("Cache-Control: no-cache") != std::string::npos);
    LAPILLI_CHECK(counted.find("no-store") == std::string::npos);
    LAPILLI_CHECK(counted.find("X-Extra: 1") != std::string::npos);
    LAPILLI_CHECK(counted.find("9\r\ndata: 1\n\n\r\n9\r\ndata: 2\n\n\r\n0\r\n\r\n") != std::string::npos);
    LAPILLI_CHECK(exchange("GET /count HTTP/1.0\r\nHost: h\r\n\r\n", "").ends_with("\r\n\r\ndata: 1\n\ndata: 2\n\n"));
    (void)exchange("GET /wait HTTP/1.1\r\nHost: h\r\n\r\n", "data: hello");
    LAPILLI_CHECK(finished.get_future().wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    LAPILLI_CHECK(left);
}

LAPILLI_TEST("relay: a connection too many is told so") {
    be::RelayOptions options;
    options.max_connections = 1;
    options.local = [](const be::LocalRequest&) -> std::optional<be::LocalResponse> { return be::LocalResponse{}; };
    be::RelayServer relay(options);
    const auto port = relay.listen();
    relay.start();
    asio::io_context io;
    asio::ip::tcp::socket first(io);
    first.connect({asio::ip::make_address_v4("127.0.0.1"), port});
    for (int i = 0; i < 500 && relay.open_connections() == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    asio::ip::tcp::socket second(io);
    second.connect({asio::ip::make_address_v4("127.0.0.1"), port});
    std::string out;
    char buffer[1024];
    boost::system::error_code ec;
    while (!ec) out.append(buffer, second.read_some(asio::buffer(buffer), ec));
    LAPILLI_CHECK(out.starts_with("HTTP/1.1 503 "));
    LAPILLI_CHECK(out.ends_with(R"({"error":"too_many_connections"})"));
}

LAPILLI_TEST("system and topology: the modes, the versions and the environment of the current catalog") {
    Lines lines;
    be::ApiRouter router(options_with(lines));
    be::BootMode mode;
    mode.service = true;
    be::VersionState versions;
    be::CatalogState catalog;
    const FakeEnv env({{"EXCUBITOR_TOPOLOGY_HOSTS", "cernere=100.84.227.24"}});
    be::add_system_routes(router, mode, versions, catalog, env);
    LAPILLI_CHECK_EQ(router.handle(request_of("GET", "/api/v1/system"))->body,
                     std::string(R"({"service":"excubitor","safe_mode":false,"log_safe_mode":false,"service_mode":true,)"
                                 R"("runtime_version":null,"build_version":null})"));
    versions.set_runtime("1.4.812");
    versions.set_build(Json{{"version", "1.4.813"}});
    const Json system = lapilli::json::parse(router.handle(request_of("GET", "/api/v1/system"))->body);
    LAPILLI_CHECK_EQ(system["runtime_version"], Json("1.4.812"));
    LAPILLI_CHECK_EQ(system["build_version"]["version"], Json("1.4.813"));

    LAPILLI_CHECK_EQ(router.handle(request_of("GET", "/api/v1/topology"))->body, std::string(R"({"env":{}})"));
    int changes = 0;
    catalog.on_change([&changes](const be::CatalogPtr&) { ++changes; });
    catalog.set(Json{{"services", Json::array({Json{{"code", "cernere"}, {"port", 8080}}})}});
    LAPILLI_CHECK_EQ(changes, 1);
    LAPILLI_CHECK_EQ(router.handle(request_of("GET", "/api/v1/topology"))->body,
                     std::string(R"({"env":{"CERNERE_PORT":"8080","CERNERE_URL":"http://100.84.227.24:8080"}})"));
    LAPILLI_CHECK(be::find_service(*catalog.get(), "cernere") != nullptr);
    LAPILLI_CHECK(be::find_service(*catalog.get(), "none") == nullptr);
}
