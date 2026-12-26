// Domain: local-control
// Stage 3d-1: ExcubitorBackendController (excubitor-backend.test.ts) with fake processes and a fake
// /health, the readiness rules (backend-readiness-*.test.ts) and the loopback HTTP parser.
#include "lapilli/test/check.hpp"

#include "supervisor/excubitor_backend.hpp"
#include "supervisor/loopback_http.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace sv = excubitor::supervisor;
using lapilli::Json;
using namespace std::chrono_literals;

namespace {

/** Fake backend processes: a spawn takes the next pid; a signal ends it (when exit_on_signal). */
struct FakeBackend {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<long long> pids;
    std::set<long long> exited;
    std::vector<std::string> tokens;
    std::vector<std::pair<long long, bool>> signals;
    std::vector<Json> statuses;
    std::vector<std::string> errors;
    std::vector<sv::BackendReadinessEvent> events;
    std::set<long long> alive_adopted;
    std::vector<long long> terminated;
    std::optional<Json> health;
    bool exit_on_signal = true;
    std::atomic<int> spawns{0};
    std::function<void(long long)> ready = [](long long) {};
    std::function<void(const std::string&)> before_spawn = [](const std::string&) {};
    std::string spawn_error;

    Json last_status() {
        std::lock_guard lock(mutex);
        return statuses.empty() ? Json() : statuses.back();
    }
    void set_health(std::optional<Json> value) {
        std::lock_guard lock(mutex);
        health = std::move(value);
    }
    bool has_error(const std::string& part) {
        std::lock_guard lock(mutex);
        for (const auto& error : errors) {
            if (error.find(part) != std::string::npos) return true;
        }
        return false;
    }
};

sv::BackendDeps deps_for(const std::shared_ptr<FakeBackend>& fake) {
    sv::BackendDeps deps;
    deps.spawn = [fake](const std::string& token) {
        fake->before_spawn(token);
        std::lock_guard lock(fake->mutex);
        if (!fake->spawn_error.empty()) {
            ++fake->spawns;
            throw std::runtime_error(fake->spawn_error);
        }
        const long long pid = fake->pids.at(static_cast<std::size_t>(fake->spawns.load()));
        ++fake->spawns;
        fake->tokens.push_back(token);
        return pid;
    };
    deps.wait_exit = [fake](long long pid) {
        std::unique_lock lock(fake->mutex);
        fake->changed.wait(lock, [&] { return fake->exited.count(pid) > 0; });
        sv::BackendExit exit;
        exit.signal = "SIGTERM";
        return exit;
    };
    deps.signal = [fake](long long pid, bool force) {
        {
            std::lock_guard lock(fake->mutex);
            fake->signals.emplace_back(pid, force);
            if (fake->exit_on_signal) fake->exited.insert(pid);
        }
        fake->changed.notify_all();
        return true;
    };
    deps.is_alive = [fake](long long pid) {
        std::lock_guard lock(fake->mutex);
        return fake->alive_adopted.count(pid) > 0;
    };
    deps.probe_health = [fake] {
        std::lock_guard lock(fake->mutex);
        sv::HealthProbe probe;
        if (fake->health) probe.body = fake->health;
        else probe.error = "fetch failed";
        return probe;
    };
    deps.wait_until_ready = [fake](long long pid) { fake->ready(pid); };
    deps.terminate_adopted = [fake](long long pid) {
        std::lock_guard lock(fake->mutex);
        fake->terminated.push_back(pid);
        fake->alive_adopted.erase(pid);
    };
    deps.on_status = [fake](const Json& status) {
        std::lock_guard lock(fake->mutex);
        fake->statuses.push_back(status);
    };
    deps.on_error = [fake](const std::string& message) {
        std::lock_guard lock(fake->mutex);
        fake->errors.push_back(message);
    };
    deps.on_readiness = [fake](const sv::BackendReadinessEvent& event) {
        std::lock_guard lock(fake->mutex);
        fake->events.push_back(event);
    };
    deps.stop_timeout = 200ms;
    deps.force_stop_timeout = 200ms;
    deps.restart_base_delay = 60s;
    return deps;
}

Json previous(const std::string& state, const std::string& desired, std::optional<long long> pid, const std::string& token,
              long long restarts = 0, std::optional<long long> startup = std::nullopt) {
    Json out = Json::object();
    out["kind"] = "excubitor-status";
    out["state"] = state;
    out["desired_state"] = desired;
    out["pid"] = pid ? Json(*pid) : Json(nullptr);
    out["restart_count"] = restarts;
    out["last_exit_code"] = nullptr;
    out["last_signal"] = nullptr;
    out["last_error"] = nullptr;
    out["instance_token"] = token.empty() ? Json(nullptr) : Json(token);
    out["last_startup_ms"] = startup ? Json(*startup) : Json(nullptr);
    return out;
}

Json health(long long pid, const std::string& token) {
    Json out = Json::object();
    out["pid"] = pid;
    out["instance_token"] = token;
    return out;
}

bool eventually(const std::function<bool()>& condition, std::chrono::milliseconds timeout = 3s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (condition()) return true;
        std::this_thread::sleep_for(2ms);
    }
    return condition();
}

std::string throws_message(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "(no throw)";
}

} // namespace

LAPILLI_TEST("readiness: wait, extend once while alive, then time out; the timeout's sources") {
    LAPILLI_CHECK(sv::readiness_decision(10, 20, true, false) == sv::ReadinessDecision::wait);
    LAPILLI_CHECK(sv::readiness_decision(20, 20, true, false) == sv::ReadinessDecision::extend);
    LAPILLI_CHECK(sv::readiness_decision(39, 20, true, true) == sv::ReadinessDecision::wait);
    LAPILLI_CHECK(sv::readiness_decision(40, 20, true, true) == sv::ReadinessDecision::timeout);
    LAPILLI_CHECK(sv::readiness_decision(1, 20, false, false) == sv::ReadinessDecision::exited);

    auto resolved = sv::resolve_backend_readiness_timeout(std::string(" 45000 "), Json(30000));
    LAPILLI_CHECK_EQ(resolved.value, 45000LL);
    LAPILLI_CHECK_EQ(resolved.source, std::string("env"));
    resolved = sv::resolve_backend_readiness_timeout(std::string("5000"), Json("30000"));
    LAPILLI_CHECK_EQ(resolved.value, 30000LL);
    LAPILLI_CHECK_EQ(resolved.source, std::string("config"));
    LAPILLI_CHECK_EQ(resolved.ignored.at(0), std::string("env: \"5000\" is not an integer within 10000..600000 ms"));
    resolved = sv::resolve_backend_readiness_timeout(std::nullopt, Json(12.5));
    LAPILLI_CHECK_EQ(resolved.value, 90000LL);
    LAPILLI_CHECK_EQ(resolved.source, std::string("default"));
    LAPILLI_CHECK_EQ(resolved.ignored.at(0), std::string("config: \"12.5\" is not an integer within 10000..600000 ms"));
    LAPILLI_CHECK_EQ(sv::resolve_backend_readiness_timeout(std::string("   "), Json()).source, std::string("default"));
}

LAPILLI_TEST("loopback HTTP: content-length, chunked and close-delimited responses") {
    auto parsed = sv::parse_http_response("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 11\r\n\r\n{\"pid\":123}", 1024);
    LAPILLI_CHECK(parsed && parsed->ok());
    LAPILLI_CHECK_EQ(parsed->body, std::string("{\"pid\":123}"));
    parsed = sv::parse_http_response("HTTP/1.1 200 OK\r\ntransfer-encoding: chunked\r\n\r\n4\r\n{\"a\"\r\n3;x=1\r\n:1}\r\n0\r\n\r\n", 1024);
    LAPILLI_CHECK(parsed.has_value());
    LAPILLI_CHECK_EQ(parsed->body, std::string("{\"a\":1}"));
    parsed = sv::parse_http_response("HTTP/1.0 503 Service Unavailable\r\n\r\ndown", 1024);
    LAPILLI_CHECK(parsed && !parsed->ok());
    LAPILLI_CHECK_EQ(parsed->status, 503);
    LAPILLI_CHECK_EQ(parsed->body, std::string("down"));
    std::string why;
    LAPILLI_CHECK(!sv::parse_http_response("garbage\r\n\r\n", 1024, &why));
    LAPILLI_CHECK_EQ(why, std::string("malformed status line"));
    LAPILLI_CHECK(!sv::parse_http_response("HTTP/1.1 200 OK\r\nContent-Length: 2048\r\n\r\n", 1024, &why));
    LAPILLI_CHECK_EQ(why, std::string("response body too large"));
    LAPILLI_CHECK(!sv::parse_http_response("HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nab", 1024));

    // Nothing listens on port 1 of the loopback: refused (or timed out), never a response.
    sv::LoopbackFailure failure;
    LAPILLI_CHECK(!sv::loopback_get(1, "/health", 500ms, &failure));
    LAPILLI_CHECK(!failure.message.empty());
}

LAPILLI_TEST("backend: concurrent starts spawn one process; the token is persisted before the spawn") {
    auto fake = std::make_shared<FakeBackend>();
    fake->pids = {1000};
    fake->before_spawn = [fake](const std::string& token) {
        const Json last = fake->last_status();
        LAPILLI_CHECK_EQ(last.at("state").get<std::string>(), std::string("starting"));
        LAPILLI_CHECK(last.at("pid").is_null());
        LAPILLI_CHECK_EQ(last.at("instance_token").get<std::string>(), token);
    };
    sv::ExcubitorBackendController controller(deps_for(fake));
    auto first = std::async(std::launch::async, [&] { return controller.start(); });
    auto second = std::async(std::launch::async, [&] { return controller.start(); });
    LAPILLI_CHECK_EQ(first.get().at("pid").get<long long>(), 1000LL);
    LAPILLI_CHECK_EQ(second.get().at("pid").get<long long>(), 1000LL);
    LAPILLI_CHECK_EQ(fake->spawns.load(), 1);
    bool published = false;
    for (const Json& status : fake->statuses) {
        if (status.at("state") == "starting" && status.at("pid") == 1000) published = true;
    }
    LAPILLI_CHECK(published);
    LAPILLI_CHECK_EQ(controller.status().at("state").get<std::string>(), std::string("running"));
    LAPILLI_CHECK_EQ(controller.stop().at("state").get<std::string>(), std::string("stopped"));
}

LAPILLI_TEST("backend: preserve leaves the running backend alone") {
    auto fake = std::make_shared<FakeBackend>();
    fake->pids = {1004};
    sv::ExcubitorBackendController controller(deps_for(fake));
    controller.start();
    controller.preserve_for_supervisor_shutdown();
    LAPILLI_CHECK(fake->signals.empty());
    const Json status = controller.status();
    LAPILLI_CHECK_EQ(status.at("state").get<std::string>(), std::string("running"));
    LAPILLI_CHECK_EQ(status.at("desired_state").get<std::string>(), std::string("running"));
    LAPILLI_CHECK_EQ(status.at("pid").get<long long>(), 1004LL);
    controller.stop();
}

LAPILLI_TEST("backend: a readiness failure terminates the child; the next start succeeds") {
    auto fake = std::make_shared<FakeBackend>();
    fake->pids = {1001, 1002};
    std::atomic<int> calls{0};
    fake->ready = [&](long long) {
        if (calls++ == 0) throw std::runtime_error("not ready");
    };
    sv::ExcubitorBackendController controller(deps_for(fake));
    LAPILLI_CHECK_EQ(throws_message([&] { controller.start(); }), std::string("not ready"));
    LAPILLI_CHECK(fake->signals.at(0) == std::make_pair(1001LL, false));
    const Json running = controller.start();
    LAPILLI_CHECK_EQ(running.at("state").get<std::string>(), std::string("running"));
    LAPILLI_CHECK_EQ(running.at("pid").get<long long>(), 1002LL);
    controller.stop();
}

LAPILLI_TEST("backend: recovery adopts a reservation or a matching identity, and never a replacement") {
    auto fake = std::make_shared<FakeBackend>();
    fake->pids = {1007};
    fake->alive_adopted = {1006};
    fake->set_health(health(1006, "reserved-token"));
    sv::ExcubitorBackendController reserved(deps_for(fake));
    const Json adopted = reserved.recover(previous("starting", "running", std::nullopt, "reserved-token", 0, 26400));
    LAPILLI_CHECK_EQ(adopted.at("state").get<std::string>(), std::string("running"));
    LAPILLI_CHECK_EQ(adopted.at("pid").get<long long>(), 1006LL);
    LAPILLI_CHECK(adopted.at("last_startup_ms").is_null()); // adopted mid-start: never measured
    LAPILLI_CHECK_EQ(fake->spawns.load(), 0);
    LAPILLI_CHECK_EQ(reserved.stop().at("pid").is_null(), true);
    LAPILLI_CHECK(fake->terminated == std::vector<long long>{1006});

    auto running = std::make_shared<FakeBackend>();
    running->alive_adopted = {4004};
    running->set_health(Json{{"pid", 4004}, {"instance_token", nullptr}, {"instance_sha256", lapilli::crypto::sha256_hex("token-4004")}});
    sv::ExcubitorBackendController again(deps_for(running));
    LAPILLI_CHECK(again.adopt(previous("running", "running", 4004, "token-4004", 1, 26400)));
    LAPILLI_CHECK_EQ(again.status().at("last_startup_ms").get<long long>(), 26400LL);
    LAPILLI_CHECK_EQ(again.status().at("restart_count").get<long long>(), 1LL);
    again.preserve_for_supervisor_shutdown();

    auto foreign = std::make_shared<FakeBackend>();
    foreign->alive_adopted = {2001};
    foreign->set_health(health(2001, "other"));
    sv::ExcubitorBackendController refusing(deps_for(foreign));
    LAPILLI_CHECK(!refusing.adopt(previous("running", "running", 2001, "token-1")));
}

LAPILLI_TEST("backend: a stopped intent is kept, and a matching orphan is stopped") {
    auto fake = std::make_shared<FakeBackend>();
    fake->pids = {2004};
    sv::ExcubitorBackendController controller(deps_for(fake));
    Json stopped = previous("stopped", "stopped", std::nullopt, "", 2);
    stopped["last_exit_code"] = 0;
    const Json kept = controller.recover(stopped);
    LAPILLI_CHECK_EQ(kept.at("state").get<std::string>(), std::string("stopped"));
    LAPILLI_CHECK_EQ(kept.at("restart_count").get<long long>(), 2LL);
    LAPILLI_CHECK_EQ(kept.at("last_exit_code").get<long long>(), 0LL);
    LAPILLI_CHECK_EQ(fake->spawns.load(), 0);

    auto orphan = std::make_shared<FakeBackend>();
    orphan->alive_adopted = {2004};
    orphan->set_health(health(2004, "stopping-token"));
    sv::ExcubitorBackendController finishing(deps_for(orphan));
    const Json done = finishing.recover(previous("stopping", "stopped", 2004, "stopping-token"));
    LAPILLI_CHECK_EQ(done.at("state").get<std::string>(), std::string("stopped"));
    LAPILLI_CHECK(done.at("pid").is_null());
    LAPILLI_CHECK(orphan->terminated == std::vector<long long>{2004});
    LAPILLI_CHECK_EQ(orphan->spawns.load(), 0);
}

LAPILLI_TEST("backend: an adopted pid whose identity changes is marked crashed, never replaced") {
    auto fake = std::make_shared<FakeBackend>();
    fake->pids = {2003};
    fake->alive_adopted = {2002};
    fake->set_health(health(2002, "token-2"));
    auto deps = deps_for(fake);
    deps.adopted_monitor_interval = 10ms;
    deps.adopted_identity_failure_threshold = 1;
    deps.restart_base_delay = 1ms;
    sv::ExcubitorBackendController controller(deps);
    LAPILLI_CHECK(controller.adopt(previous("running", "running", 2002, "token-2")));
    fake->set_health(health(9999, "foreign-token"));
    LAPILLI_CHECK(eventually([&] { return controller.status().at("state") == "crashed"; }));
    std::this_thread::sleep_for(30ms);
    LAPILLI_CHECK(fake->terminated.empty());
    LAPILLI_CHECK_EQ(fake->spawns.load(), 0);
    LAPILLI_CHECK_EQ(controller.status().at("pid").get<long long>(), 2002LL);
    LAPILLI_CHECK_EQ(throws_message([&] { controller.start(); }), std::string("refusing to replace unverified live Excubitor pid=2002"));
    controller.preserve_for_supervisor_shutdown();
}

LAPILLI_TEST("backend: spawn failures back off 1x, 2x, ...") {
    auto fake = std::make_shared<FakeBackend>();
    fake->spawn_error = "spawn denied";
    auto deps = deps_for(fake);
    deps.restart_base_delay = 60ms;
    deps.restart_max_delay = 600ms;
    sv::ExcubitorBackendController controller(deps);
    LAPILLI_CHECK_EQ(throws_message([&] { controller.start(); }), std::string("spawn denied"));
    LAPILLI_CHECK_EQ(controller.status().at("restart_count").get<long long>(), 1LL);
    const auto started = std::chrono::steady_clock::now();
    LAPILLI_CHECK(eventually([&] { return fake->spawns.load() == 2; }));
    const auto first_retry = std::chrono::steady_clock::now() - started;
    LAPILLI_CHECK(first_retry >= 50ms);
    LAPILLI_CHECK(eventually([&] { return controller.status().at("restart_count") == 2; }));
    LAPILLI_CHECK(eventually([&] { return fake->spawns.load() == 3; }));
    const auto second_retry = std::chrono::steady_clock::now() - started;
    LAPILLI_CHECK(second_retry >= 170ms); // 60 ms, then 120 ms
    controller.stop();
    const int after_stop = fake->spawns.load();
    std::this_thread::sleep_for(300ms);
    LAPILLI_CHECK_EQ(fake->spawns.load(), after_stop);
}

LAPILLI_TEST("backend: consecutive health identity failures terminate the owned backend, which is restarted") {
    auto fake = std::make_shared<FakeBackend>();
    fake->pids = {3001, 3002};
    std::atomic<bool> healthy{true};
    auto deps = deps_for(fake);
    deps.probe_health = [fake, &healthy] {
        sv::HealthProbe probe;
        std::lock_guard lock(fake->mutex);
        if (healthy && !fake->tokens.empty()) {
            probe.body = health(fake->pids.at(fake->tokens.size() - 1), fake->tokens.back());
        } else {
            probe.error = "fetch failed";
        }
        return probe;
    };
    deps.health_monitor_interval = 20ms;
    deps.health_failure_threshold = 2;
    deps.restart_base_delay = 1ms;
    sv::ExcubitorBackendController controller(deps);
    controller.start();

    healthy = false;
    std::this_thread::sleep_for(25ms); // one failure
    healthy = true;
    std::this_thread::sleep_for(60ms);
    LAPILLI_CHECK_EQ(fake->spawns.load(), 1);
    LAPILLI_CHECK(fake->errors.empty());

    healthy = false;
    LAPILLI_CHECK(eventually([&] { return fake->spawns.load() == 2; }));
    healthy = true;
    LAPILLI_CHECK(fake->signals.at(0) == std::make_pair(3001LL, false));
    LAPILLI_CHECK(fake->has_error("health identity failed 2 consecutive checks; terminating pid=3001"));
    LAPILLI_CHECK(eventually([&] { return controller.status().at("state") == "running" && controller.status().at("pid") == 3002; }));
    controller.stop();
}

LAPILLI_TEST("backend: readiness is extended once while alive, then ready; or it gives up and terminates") {
    auto fake = std::make_shared<FakeBackend>();
    fake->pids = {4002};
    std::atomic<bool> healthy{false};
    auto deps = deps_for(fake);
    deps.wait_until_ready = nullptr; // the /health poll
    deps.readiness_timeout_ms = [] { return 40LL; };
    deps.readiness_poll = 5ms;
    deps.probe_health = [fake, &healthy] {
        sv::HealthProbe probe;
        std::lock_guard lock(fake->mutex);
        if (healthy && !fake->tokens.empty()) probe.body = health(4002, fake->tokens.back());
        else probe.error = "fetch failed";
        return probe;
    };
    deps.on_readiness = [fake, &healthy](const sv::BackendReadinessEvent& event) {
        std::lock_guard lock(fake->mutex);
        fake->events.push_back(event);
        if (event.kind == "extended") healthy = true; // the slow backend finally listens
    };
    sv::ExcubitorBackendController controller(deps);
    const Json running = controller.start();
    LAPILLI_CHECK_EQ(running.at("state").get<std::string>(), std::string("running"));
    LAPILLI_CHECK(fake->signals.empty());
    LAPILLI_CHECK_EQ(fake->events.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(fake->events[0].kind, std::string("extended"));
    LAPILLI_CHECK_EQ(fake->events[0].timeout_ms, 40LL);
    LAPILLI_CHECK_EQ(fake->events[0].last_error, std::string("fetch failed"));
    LAPILLI_CHECK_EQ(fake->events[1].kind, std::string("ready"));
    LAPILLI_CHECK(running.at("last_startup_ms").is_number());
    controller.stop();

    auto slow = std::make_shared<FakeBackend>();
    slow->pids = {4003};
    auto failing = deps_for(slow);
    failing.wait_until_ready = nullptr;
    failing.readiness_timeout_ms = [] { return 20LL; };
    failing.readiness_poll = 5ms;
    sv::ExcubitorBackendController giving_up(failing);
    LAPILLI_CHECK_EQ(throws_message([&] { giving_up.start(); }),
                     std::string("Excubitor backend health readiness timed out after 40ms (20ms extended once while the process was alive): "
                                 "fetch failed"));
    LAPILLI_CHECK(slow->signals.at(0) == std::make_pair(4003LL, false));
    LAPILLI_CHECK_EQ(slow->events.size(), std::size_t{1});
    LAPILLI_CHECK(eventually([&] { return giving_up.status().at("state") == "crashed"; }));
    LAPILLI_CHECK(giving_up.status().at("last_startup_ms").is_null());
    giving_up.stop();
}

LAPILLI_TEST("backend: a persist failure before the spawn and an occupied port refuse to start") {
    auto fake = std::make_shared<FakeBackend>();
    fake->pids = {5001};
    auto deps = deps_for(fake);
    deps.on_status = [](const Json&) { throw std::runtime_error("disk full"); };
    sv::ExcubitorBackendController controller(deps);
    LAPILLI_CHECK_EQ(throws_message([&] { controller.start(); }), std::string("disk full"));
    LAPILLI_CHECK_EQ(fake->spawns.load(), 0);
    LAPILLI_CHECK_EQ(controller.status().at("last_error").get<std::string>(),
                     std::string("failed to persist Excubitor launch reservation: disk full"));

    auto occupied = std::make_shared<FakeBackend>();
    occupied->pids = {5002};
    occupied->set_health(health(777, "someone"));
    auto checking = deps_for(occupied);
    checking.spawn_checks_occupant = true;
    sv::ExcubitorBackendController refusing(checking);
    LAPILLI_CHECK_EQ(throws_message([&] { refusing.start(); }), std::string("Excubitor port is already served by unowned pid=777"));
    LAPILLI_CHECK_EQ(occupied->spawns.load(), 0);
}

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace {

#ifdef _WIN32
using RawSocket = SOCKET;
void close_raw(RawSocket socket) { closesocket(socket); }
#else
using RawSocket = int;
void close_raw(RawSocket socket) { ::close(socket); }
#endif

/** One-shot HTTP server on 127.0.0.1: answers the first request with `response`, in two writes. */
class OneShotServer {
public:
    explicit OneShotServer(std::string response) : response_(std::move(response)) {
#ifdef _WIN32
        WSADATA data;
        WSAStartup(MAKEWORD(2, 2), &data);
#endif
        listener_ = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes sockaddr* (§C2.5)
        ::bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof(address));
        ::listen(listener_, 1);
        socklen_t length = sizeof(address);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes sockaddr* (§C2.5)
        ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &length);
        port_ = ntohs(address.sin_port);
        thread_ = std::thread([this] {
            const RawSocket client = ::accept(listener_, nullptr, nullptr);
            char buffer[4096];
            std::string request;
            while (request.find("\r\n\r\n") == std::string::npos) {
                const auto got = ::recv(client, buffer, sizeof(buffer), 0);
                if (got <= 0) break;
                request.append(buffer, static_cast<std::size_t>(got));
            }
            request_ = request;
            const std::size_t half = response_.size() / 2;
            ::send(client, response_.data(), static_cast<int>(half), 0);
            std::this_thread::sleep_for(20ms);
            ::send(client, response_.data() + half, static_cast<int>(response_.size() - half), 0);
            close_raw(client);
        });
    }
    ~OneShotServer() {
        if (thread_.joinable()) thread_.join();
        close_raw(listener_);
    }
    int port() const { return port_; }
    std::string request() {
        if (thread_.joinable()) thread_.join();
        return request_;
    }

private:
    std::string response_;
    RawSocket listener_;
    int port_ = 0;
    std::string request_;
    std::thread thread_;
};

} // namespace

LAPILLI_TEST("loopback HTTP: a real GET over the loopback, answered in pieces") {
    OneShotServer chunked("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                          "f\r\n{\"pid\":4242,\"in\r\n14\r\nstance_token\":\"t-1\"}\r\n0\r\n\r\n");
    const auto response = sv::loopback_get(chunked.port(), "/health", 2000ms);
    LAPILLI_CHECK(response.has_value());
    LAPILLI_CHECK_EQ(response->status, 200);
    LAPILLI_CHECK_EQ(response->body, std::string("{\"pid\":4242,\"instance_token\":\"t-1\"}"));
    const std::string request = chunked.request();
    LAPILLI_CHECK(request.rfind("GET /health HTTP/1.1\r\nHost: 127.0.0.1:" + std::to_string(chunked.port()) + "\r\n", 0) == 0);

    OneShotServer failing("HTTP/1.1 500 Internal Server Error\r\nContent-Length: 4\r\n\r\nboom");
    const auto error = sv::loopback_get(failing.port(), "/health", 2000ms);
    LAPILLI_CHECK(error && !error->ok());
    LAPILLI_CHECK_EQ(error->body, std::string("boom"));
}

LAPILLI_TEST("backend runtime: native when excubitor-backend sits next to the supervisor, node on request") {
#ifdef _WIN32
    const std::string self = "C:/ex/data/native-supervisor/excubitor-supervisor.exe";
    const std::string exe = "C:/ex/data/native-supervisor/excubitor-backend.exe";
#else
    const std::string self = "/ex/bin/excubitor-supervisor";
    const std::string exe = "/ex/bin/excubitor-backend";
#endif
    const auto there = [&exe](const std::string& path) { return path == exe; };
    const auto absent = [](const std::string&) { return false; };
    LAPILLI_CHECK_EQ(sv::select_native_backend(std::nullopt, self, there), exe);
    LAPILLI_CHECK_EQ(sv::select_native_backend(std::string(" "), self, there), exe);
    LAPILLI_CHECK_EQ(sv::select_native_backend(std::nullopt, self, absent), std::string());
    LAPILLI_CHECK_EQ(sv::select_native_backend(std::string("node"), self, there), std::string());
    LAPILLI_CHECK_EQ(sv::select_native_backend(std::string("native"), self, there), exe);
    std::string why;
    try {
        sv::select_native_backend(std::string("native"), self, absent);
    } catch (const std::invalid_argument& error) {
        why = error.what();
    }
    LAPILLI_CHECK_EQ(why, "EXCUBITOR_BACKEND_RUNTIME=native but " + exe + " does not exist");
    why.clear();
    try {
        sv::select_native_backend(std::string("deno"), self, there);
    } catch (const std::invalid_argument& error) {
        why = error.what();
    }
    LAPILLI_CHECK_EQ(why, std::string("EXCUBITOR_BACKEND_RUNTIME must be node or native (got 'deno')"));
}
