// Domain: local-control
// Stage 3a: the server over a real endpoint (named pipe / Unix socket), driven by the stage-1
// client (src/local-control/client-server.test.ts and server.test.ts).
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"

#include "local_control/connection.hpp"
#include "local_control/protocol.hpp"
#include "local_control/transport.hpp"
#include "supervisor/listener.hpp"
#include "supervisor/response.hpp"
#include "supervisor/server.hpp"

#include <atomic>
#include <filesystem>
#include <future>
#include <thread>

#ifndef _WIN32
#include <csignal>
#include <sys/wait.h>
#include <unistd.h>
#endif

using excubitor::supervisor::Dispatch;
using excubitor::supervisor::Json;
using excubitor::supervisor::ListenError;
using excubitor::supervisor::Request;
using excubitor::supervisor::Server;
using excubitor::supervisor::ServerOptions;
namespace lc = excubitor::local_control;
namespace sv = excubitor::supervisor;
using namespace std::chrono_literals;

namespace {

std::string test_endpoint() {
    const std::string name = "excubitor-native-test-" + lapilli::crypto::random_hex(8);
#ifdef _WIN32
    return "\\\\.\\pipe\\" + name;
#else
    return (std::filesystem::temp_directory_path() / (name + ".sock")).string();
#endif
}

Dispatch status_of(const Request& request) {
    Json payload = Json::object();
    payload["kind"] = "service-status";
    payload["code"] = request.code;
    payload["runtime"] = "node";
    payload["state"] = "stopped";
    payload["running"] = false;
    payload["pid"] = nullptr;
    return {sv::completed_response(request.operation_id, payload), {}};
}

ServerOptions options_for(const std::string& endpoint, std::function<Dispatch(const Request&)> handler) {
    ServerOptions options;
    options.endpoint = endpoint;
    options.handler = std::move(handler);
    return options;
}

Json round_trip(const std::string& endpoint, const std::string& line) {
    lc::ExchangeOptions options;
    options.endpoint = endpoint;
    options.timeout = 5000ms;
    return Json::parse(lc::exchange_line(options, line));
}

/** Writes raw bytes and collects `count` response lines. */
std::vector<Json> raw_exchange(const std::string& endpoint, const std::string& bytes, std::size_t count) {
    auto connection = lc::connect_endpoint(endpoint, 5000ms);
    connection->write_all(bytes, 5000ms);
    std::string received;
    std::vector<Json> lines;
    while (lines.size() < count) {
        const auto chunk = connection->read_some(5000ms);
        if (!chunk) break;
        received += *chunk;
        std::size_t newline;
        while ((newline = received.find('\n')) != std::string::npos) {
            lines.push_back(Json::parse(received.substr(0, newline)));
            received.erase(0, newline + 1);
        }
    }
    return lines;
}

const std::string kStatusLine =
    R"({"protocol_version":1,"operation_id":"op-1","target":{"kind":"service","code":"demo"},"action":"status","actor":"test"})";

} // namespace

LAPILLI_TEST("server round-trips newline JSON and reports bad lines like server.ts") {
    const std::string endpoint = test_endpoint();
    Server server(options_for(endpoint, status_of));
    server.listen();

    const Json response = round_trip(endpoint, kStatusLine);
    LAPILLI_CHECK_EQ(response["state"], Json("completed"));
    LAPILLI_CHECK_EQ(response["payload"]["code"], Json("demo"));
    lc::canonical_response(response);

    const Json not_json = round_trip(endpoint, "{not json");
    LAPILLI_CHECK_EQ(not_json["operation_id"], Json("invalid"));
    LAPILLI_CHECK_EQ(not_json["error"]["code"], Json("INVALID_JSON"));
    LAPILLI_CHECK_EQ(not_json["error"]["message"], Json("request is not valid JSON"));

    const Json refused = round_trip(endpoint, R"({"protocol_version":1,"operation_id":"bad op","action":"status"})");
    LAPILLI_CHECK_EQ(refused["operation_id"], Json("bad op"));
    LAPILLI_CHECK_EQ(refused["error"]["code"], Json("INVALID_REQUEST"));

    // Several lines in one write (CRLF and LF) come back in order on one connection.
    std::string second = kStatusLine;
    second.replace(second.find("op-1"), 4, "op-2");
    const std::vector<Json> both = raw_exchange(endpoint, kStatusLine + "\r\n\n" + second + "\n", 2);
    LAPILLI_CHECK_EQ(both.size(), 2u);
    LAPILLI_CHECK_EQ(both[0]["operation_id"], Json("op-1"));
    LAPILLI_CHECK_EQ(both[1]["operation_id"], Json("op-2"));

    const std::vector<Json> too_large = raw_exchange(endpoint, std::string(70 * 1024, 'x'), 1);
    LAPILLI_CHECK_EQ(too_large.size(), 1u);
    LAPILLI_CHECK_EQ(too_large[0]["error"]["code"], Json("FRAME_TOO_LARGE"));
    LAPILLI_CHECK_EQ(too_large[0]["error"]["message"], Json("local-control frame exceeds 65536 bytes"));
    server.close();
}

LAPILLI_TEST("a handler exception answers INTERNAL_ERROR and the server keeps serving") {
    const std::string endpoint = test_endpoint();
    std::atomic<int> calls = 0;
    std::vector<std::string> errors;
    ServerOptions options = options_for(endpoint, [&](const Request& request) -> Dispatch {
        if (calls++ == 0) throw std::runtime_error("state write failed");
        return status_of(request);
    });
    options.on_error = [&](const std::string& message) { errors.push_back(message); };
    Server server(options);
    server.listen();
    const Json failed = round_trip(endpoint, kStatusLine);
    LAPILLI_CHECK_EQ(failed["error"]["code"], Json("INTERNAL_ERROR"));
    LAPILLI_CHECK_EQ(failed["error"]["message"], Json("state write failed"));
    LAPILLI_CHECK_EQ(round_trip(endpoint, kStatusLine)["state"], Json("completed"));
    server.close();
    LAPILLI_CHECK_EQ(errors.size(), 1u);
}

LAPILLI_TEST("after_reply runs only after the acknowledgement was written") {
    const std::string endpoint = test_endpoint();
    std::promise<void> ran;
    std::atomic<bool> restarted = false;
    Server server(options_for(endpoint, [&](const Request& request) -> Dispatch {
        return {sv::accepted_response(request.operation_id, "excubitor"), [&] {
                    restarted = true;
                    ran.set_value();
                }};
    }));
    server.listen();
    const Json response = round_trip(
        endpoint,
        R"({"protocol_version":1,"operation_id":"deferred-restart-001","target":{"kind":"excubitor"},"action":"restart","actor":"test","dispatch":"prepare"})");
    LAPILLI_CHECK_EQ(response["state"], Json("accepted"));
    LAPILLI_CHECK(ran.get_future().wait_for(5s) == std::future_status::ready);
    LAPILLI_CHECK(restarted.load());
    server.close();
}

LAPILLI_TEST("one endpoint has one owner; close releases it and drops idle clients") {
    const std::string endpoint = test_endpoint();
    Server first(options_for(endpoint, status_of));
    first.listen();
    Server second(options_for(endpoint, status_of));
    bool refused = false;
    try {
        second.listen();
    } catch (const ListenError& error) {
        refused = error.code() == "EADDRINUSE";
    }
    LAPILLI_CHECK(refused);

    // An idle client must not keep close() waiting.
    auto idle = lc::connect_endpoint(endpoint, 5000ms);
    first.close();
    LAPILLI_CHECK_THROWS(round_trip(endpoint, kStatusLine));

    Server again(options_for(endpoint, status_of));
    again.listen();
    LAPILLI_CHECK_EQ(round_trip(endpoint, kStatusLine)["state"], Json("completed"));
    again.close();
}

#ifndef _WIN32
LAPILLI_TEST("an owner that was killed leaves the endpoint free, though a service it started goes on") {
    const std::string endpoint = test_endpoint();
    int told[2];
    LAPILLI_CHECK(pipe(told) == 0);
    const pid_t owner = fork();
    if (owner == 0) {
        const auto listener = sv::listen_endpoint(endpoint);
        const pid_t service = fork();
        if (service == 0) {
            execl("/bin/sleep", "sleep", "30", static_cast<char*>(nullptr));
            _exit(127);
        }
        // Long enough for the exec.
        std::this_thread::sleep_for(300ms);
        (void)!write(told[1], &service, sizeof service);
        for (;;) pause();
    }
    pid_t service = 0;
    LAPILLI_CHECK(read(told[0], &service, sizeof service) == static_cast<ssize_t>(sizeof service));
    kill(owner, SIGKILL);
    waitpid(owner, nullptr, 0);
    LAPILLI_CHECK(kill(service, 0) == 0);
    std::string failed;
    try {
        sv::listen_endpoint(endpoint)->release();
    } catch (const ListenError& error) {
        failed = error.what();
    }
    kill(service, SIGKILL);
    close(told[0]);
    close(told[1]);
    LAPILLI_CHECK_EQ(failed, std::string());
}
#endif

LAPILLI_TEST("concurrent clients are served in parallel") {
    const std::string endpoint = test_endpoint();
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    Server server(options_for(endpoint, [&](const Request& request) {
        if (request.code == "slow") released.wait();
        return status_of(request);
    }));
    server.listen();
    std::string slow = kStatusLine;
    slow.replace(slow.find("demo"), 4, "slow");
    auto pending = std::async(std::launch::async, [&] { return round_trip(endpoint, slow); });
    std::this_thread::sleep_for(50ms);
    for (int i = 0; i < 8; ++i) {
        LAPILLI_CHECK_EQ(round_trip(endpoint, kStatusLine)["state"], Json("completed"));
    }
    release.set_value();
    const Json slow_response = pending.get();
    LAPILLI_CHECK_EQ(slow_response["payload"]["code"], Json("slow"));
    server.close();
}
