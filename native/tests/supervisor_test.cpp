// Domain: local-control
// Stage 3a: request validation (messages checked against zod with Node), response bounds,
// TargetQueue, StateStore and Dispatcher, transcribed from src/local-control/*.test.ts.
#include "lapilli/test/check.hpp"

#include "local_control/protocol.hpp"
#include "supervisor/dispatcher.hpp"
#include "supervisor/request.hpp"
#include "supervisor/response.hpp"
#include "supervisor/state_store.hpp"
#include "supervisor/target_queue.hpp"
#include "support/test_support.hpp"

#include <atomic>
#include <future>
#include <thread>
#include <vector>

using excubitor::supervisor::Dispatch;
using excubitor::supervisor::Dispatcher;
using excubitor::supervisor::Host;
using excubitor::supervisor::Json;
using excubitor::supervisor::Request;
using excubitor::supervisor::StateStore;
using excubitor::supervisor::StateStoreOptions;
using excubitor::supervisor::TargetQueue;
namespace sv = excubitor::supervisor;
using namespace std::chrono_literals;

namespace {

Json base() {
    return Json::parse(
        R"({"protocol_version":1,"operation_id":"op-1","target":{"kind":"service","code":"demo"},"action":"status","actor":"t"})");
}

Json with(Json value, const std::string& key, const Json& field) {
    value[key] = field;
    return value;
}

Json without(Json value, const std::string& key) {
    value.erase(key);
    return value;
}

std::string issue(const Json& value) {
    auto parsed = sv::parse_request(value);
    if (auto* message = std::get_if<std::string>(&parsed)) return *message;
    return "OK";
}

Json status(const std::string& state) {
    const bool stopped = state == "stopped";
    Json value = Json::object();
    value["kind"] = "excubitor-status";
    value["state"] = state;
    value["desired_state"] = stopped ? "stopped" : "running";
    value["pid"] = stopped ? Json(nullptr) : Json(4321);
    value["restart_count"] = 0;
    value["last_exit_code"] = nullptr;
    value["last_signal"] = nullptr;
    value["last_error"] = nullptr;
    value["instance_token"] = stopped ? Json(nullptr) : Json("test-token");
    value["last_startup_ms"] = nullptr;
    return value;
}

Request excubitor_request(const std::string& id, const std::string& action, const std::string& dispatch) {
    Request request;
    request.operation_id = id;
    request.target_kind = "excubitor";
    request.action = action;
    request.actor = "test";
    request.dispatch = dispatch;
    return request;
}

Host host_with(std::function<Json(const std::string&)> excubitor) {
    Host host;
    host.excubitor = std::move(excubitor);
    host.execute_service = [](const Request& request) {
        return sv::completed_response(request.operation_id, Json{{"kind", "service-status"}});
    };
    host.now = [] { return std::string("2026-12-13T00:00:00.000Z"); };
    return host;
}

StateStoreOptions memory_store() {
    StateStoreOptions options;
    options.persist = [](const Json&) {};
    return options;
}

} // namespace

LAPILLI_TEST("parse_request reports zod's first issue message") {
    LAPILLI_CHECK_EQ(issue(nullptr), std::string("Expected object, received null"));
    LAPILLI_CHECK_EQ(issue(Json::array()), std::string("Expected object, received array"));
    LAPILLI_CHECK_EQ(issue(Json::object()), std::string("Invalid literal value, expected 1"));
    LAPILLI_CHECK_EQ(issue(base()), std::string("OK"));
    LAPILLI_CHECK_EQ(issue(with(base(), "protocol_version", "1")), std::string("Invalid literal value, expected 1"));
    LAPILLI_CHECK_EQ(issue(with(base(), "operation_id", "")),
                     std::string("String must contain at least 1 character(s)"));
    LAPILLI_CHECK_EQ(issue(with(base(), "operation_id", "a b")), std::string("Invalid"));
    LAPILLI_CHECK_EQ(issue(with(base(), "operation_id", std::string(129, 'x'))),
                     std::string("String must contain at most 128 character(s)"));
    LAPILLI_CHECK_EQ(issue(with(base(), "operation_id", 5)), std::string("Expected string, received number"));
    LAPILLI_CHECK_EQ(issue(without(base(), "target")), std::string("Required"));
    LAPILLI_CHECK_EQ(issue(with(base(), "target", Json::object())),
                     std::string("Invalid discriminator value. Expected 'service' | 'excubitor'"));
    LAPILLI_CHECK_EQ(issue(with(base(), "target", Json{{"kind", "service"}})), std::string("Required"));
    LAPILLI_CHECK_EQ(issue(with(base(), "target", Json{{"kind", "excubitor"}, {"code", "x"}})),
                     std::string("Unrecognized key(s) in object: 'code'"));
    LAPILLI_CHECK_EQ(issue(with(base(), "action", "bogus")),
                     std::string("Invalid enum value. Expected 'start' | 'stop' | 'restart' | 'status' | 'kill-port' | "
                                 "'claude-port-fix', received 'bogus'"));
    LAPILLI_CHECK_EQ(issue(with(base(), "action", 3)),
                     std::string("Expected 'start' | 'stop' | 'restart' | 'status' | 'kill-port' | 'claude-port-fix', "
                                 "received number"));
    LAPILLI_CHECK_EQ(issue(with(base(), "dispatch", nullptr)),
                     std::string("Expected 'execute' | 'prepare' | 'commit', received null"));
    LAPILLI_CHECK_EQ(issue(with(with(base(), "extra", 1), "more", 2)),
                     std::string("Unrecognized key(s) in object: 'extra', 'more'"));
    LAPILLI_CHECK_EQ(issue(with(with(base(), "extra", 1), "action", "bogus")).rfind("Invalid enum value.", 0), 0u);
    LAPILLI_CHECK_EQ(issue(with(base(), "parameters", Json{{"port", 1}})),
                     std::string("parameters are supported only for emergency actions"));
    Json kill = with(base(), "action", "kill-port");
    LAPILLI_CHECK_EQ(issue(with(kill, "parameters", Json{{"port", 0}})),
                     std::string("Number must be greater than or equal to 1"));
    LAPILLI_CHECK_EQ(issue(with(kill, "parameters", Json{{"port", 1.5}})), std::string("Expected integer, received float"));
    LAPILLI_CHECK_EQ(issue(with(kill, "parameters", Json{{"port", "80"}})),
                     std::string("Expected number, received string"));
    const Json restart = with(base(), "action", "restart");
    LAPILLI_CHECK_EQ(issue(with(restart, "parameters", Json{{"build", "never"}})), std::string("OK"));
    LAPILLI_CHECK_EQ(issue(with(restart, "parameters", Json{{"build", "auto"}})), std::string("OK"));
    LAPILLI_CHECK_EQ(issue(with(restart, "parameters", Json{{"build", "no"}})),
                     std::string("Invalid enum value. Expected 'auto' | 'never', received 'no'"));
    LAPILLI_CHECK_EQ(issue(with(restart, "parameters", Json{{"build", "never"}, {"port", 1}})),
                     std::string("parameters are supported only for emergency actions"));
    LAPILLI_CHECK_EQ(issue(with(restart, "parameters", Json::object())), std::string("parameters are supported only for emergency actions"));
    LAPILLI_CHECK_EQ(issue(with(kill, "parameters", Json{{"build", "never"}})),
                     std::string("build is supported only for service start and restart"));
    LAPILLI_CHECK_EQ(issue(with(with(restart, "target", Json{{"kind", "excubitor"}}), "parameters", Json{{"build", "never"}})),
                     std::string("build is supported only for service start and restart"));
    LAPILLI_CHECK_EQ(issue(with(kill, "target", Json{{"kind", "excubitor"}})),
                     std::string("emergency actions require a service target"));
    LAPILLI_CHECK_EQ(issue(with(with(base(), "extra", 1), "parameters", Json{{"port", 1}})),
                     std::string("Unrecognized key(s) in object: 'extra'"));
    // Lengths are UTF-16 units: 128 'é' pass, 65 emoji (130 units) do not.
    std::string accents;
    for (int i = 0; i < 128; ++i) accents += "\xC3\xA9";
    LAPILLI_CHECK_EQ(issue(with(base(), "target", Json{{"kind", "service"}, {"code", accents}})), std::string("OK"));
    std::string emoji;
    for (int i = 0; i < 65; ++i) emoji += "\xF0\x9F\x98\x80";
    LAPILLI_CHECK_EQ(issue(with(base(), "target", Json{{"kind", "service"}, {"code", emoji}})),
                     std::string("String must contain at most 128 character(s)"));

    const Request parsed = std::get<Request>(sv::parse_request(base()));
    LAPILLI_CHECK_EQ(parsed.dispatch, std::string("execute"));
    LAPILLI_CHECK_EQ(parsed.target_key(), std::string("service:demo"));
    LAPILLI_CHECK_EQ(sv::read_operation_id(Json{{"operation_id", ""}}), std::string("invalid"));
    LAPILLI_CHECK_EQ(sv::read_operation_id(Json{{"operation_id", "x y"}}), std::string("x y"));
}

LAPILLI_TEST("failed responses are bounded and keep surrogate pairs whole") {
    const Json response = sv::failed_response("bounded-operation", "CONTROL_FAILED", std::string(100000, '\x02'));
    LAPILLI_CHECK(lapilli::json::stringify(response).size() < 64 * 1024);
    LAPILLI_CHECK(lapilli::json::stringify(response["error"]["message"]).size() <= sv::kErrorJsonBytes);
    excubitor::local_control::canonical_response(response);

    std::string smiles;
    for (int i = 0; i < 100000; ++i) smiles += "\xF0\x9F\x98\x80";
    const sv::Truncated bounded = sv::truncate_json_string(smiles, sv::kOutputJsonBytes);
    LAPILLI_CHECK(bounded.truncated);
    LAPILLI_CHECK_EQ(bounded.value.size() % 4, 0u);
    LAPILLI_CHECK(bounded.value.size() + 2 <= sv::kOutputJsonBytes);

    const sv::Truncated quotes = sv::truncate_json_string(std::string(100000, '"'), 10);
    LAPILLI_CHECK_EQ(quotes.value, std::string(4, '"'));  // "\"\"\"\"" is 10 bytes
    LAPILLI_CHECK(!sv::truncate_json_string("short", 100).truncated);
    LAPILLI_CHECK_EQ(sv::failed_response("x", "C", "")["error"]["message"],
                     Json("local-control operation failed"));
}

LAPILLI_TEST("TargetQueue serializes one target in order and lets others run") {
    TargetQueue queue;
    std::vector<std::string> events;
    std::mutex events_mutex;
    auto push = [&](const std::string& event) {
        std::lock_guard lock(events_mutex);
        events.push_back(event);
    };
    std::promise<void> gate;
    std::shared_future<void> released = gate.get_future().share();
    std::promise<void> started;
    std::thread first([&] {
        queue.run("service:a", [&] {
            push("first:start");
            started.set_value();
            released.wait();
            push("first:end");
        });
    });
    started.get_future().wait();
    std::thread second([&] { queue.run("service:a", [&] { push("second"); }); });
    queue.run("service:b", [&] { push("b"); });
    std::this_thread::sleep_for(50ms);
    {
        std::lock_guard lock(events_mutex);
        LAPILLI_CHECK_EQ(events, (std::vector<std::string>{"first:start", "b"}));
    }
    LAPILLI_CHECK(!queue.drain_for(10ms));
    gate.set_value();
    first.join();
    second.join();
    LAPILLI_CHECK(queue.drain_for(1s));
    LAPILLI_CHECK_EQ(events, (std::vector<std::string>{"first:start", "b", "first:end", "second"}));
}

LAPILLI_TEST("StateStore recovers after a failed write and rolls back a failed acceptance") {
    int attempt = 0;
    std::vector<std::string> persisted;
    StateStoreOptions options;
    options.persist = [&](const Json& state) {
        attempt += 1;
        if (attempt == 2) throw std::runtime_error("disk temporarily unavailable");
        persisted.push_back(lapilli::json::stringify(state));
    };
    StateStore store("unused.json", options);
    store.initialize(1234, "2026-07-12T00:00:00.000Z");
    LAPILLI_CHECK_THROWS(store.record_excubitor(status("running")));
    store.record_excubitor(status("stopped"));
    LAPILLI_CHECK_EQ(attempt, 3);
    LAPILLI_CHECK_EQ(Json::parse(persisted.back())["excubitor"]["state"], Json("stopped"));

    attempt = 0;
    StateStore rollback("unused.json", options);
    rollback.initialize(1234, "2026-07-12T00:00:00.000Z");
    const Json accepted = sv::accepted_response("retryable-operation", "excubitor");
    LAPILLI_CHECK_THROWS(rollback.record_accepted("retryable-operation", "excubitor", "restart", "t1", accepted,
                                                  "test-actor", "prepare"));
    LAPILLI_CHECK(!rollback.get_operation("retryable-operation"));
    rollback.record_accepted("retryable-operation", "excubitor", "restart", "t2", accepted, "test-actor", "prepare");
    LAPILLI_CHECK_EQ(rollback.get_operation("retryable-operation")->dispatch, std::string("prepare"));
}

LAPILLI_TEST("StateStore keeps a completed result in memory when its write fails") {
    int attempt = 0;
    StateStoreOptions options;
    options.persist = [&](const Json&) {
        attempt += 1;
        if (attempt == 3) throw std::runtime_error("completion write failed");
    };
    StateStore store("unused.json", options);
    store.initialize(1234, "2026-07-12T00:00:00.000Z");
    store.record_accepted("done", "excubitor", "restart", "t1", sv::accepted_response("done", "excubitor"), "unknown",
                          "execute");
    LAPILLI_CHECK_THROWS(store.record_completed("done", "t2", sv::completed_response("done", status("running"))));
    LAPILLI_CHECK_EQ(store.get_operation("done")->response["state"], Json("completed"));
}

LAPILLI_TEST("StateStore file: interrupted operations, schema order and the last 100") {
    excubitor::test::TempDir dir;
    const std::string path = dir.file("data/local-control-state.json");
    {
        StateStore store(lapilli::fs::from_utf8(path));
        store.initialize(10, "2026-01-01T00:00:00.000Z");
        for (int i = 0; i < 105; ++i) {
            const std::string id = "op-" + std::to_string(i);
            store.record_accepted(id, "excubitor", "restart", "t", sv::accepted_response(id, "excubitor"), "test",
                                  "prepare");
        }
        store.record_completed("op-104", "t-done", sv::completed_response("op-104", status("running")));
        store.record_excubitor(status("running"));
        const Json written = Json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(path), 1u << 20));
        LAPILLI_CHECK_EQ(written["operations"].size(), 100u);
        // recordCompleted adds completed_at after response, as the Node object does.
        Json last = written["operations"].back();
        std::vector<std::string> keys;
        for (const auto& [key, value] : last.items()) keys.push_back(key);
        LAPILLI_CHECK_EQ(keys.back(), std::string("completed_at"));
    }
    StateStore reopened(lapilli::fs::from_utf8(path));
    reopened.initialize(11, "2026-01-02T00:00:00.000Z");
    const auto interrupted = reopened.get_operation("op-50");
    LAPILLI_CHECK_EQ(interrupted->response["error"]["code"], Json("INTERRUPTED"));
    LAPILLI_CHECK_EQ(reopened.get_operation("op-104")->response["state"], Json("completed"));
    LAPILLI_CHECK(!reopened.get_operation("op-0"));
    LAPILLI_CHECK_EQ((*reopened.excubitor_status())["state"], Json("running"));
    const Json snapshot = reopened.snapshot();
    LAPILLI_CHECK_EQ(snapshot["supervisor"]["pid"], Json(11));

    dir.write("bad.json", R"({"version":1,"supervisor":{"pid":1,"started_at":"x"},"operations":[],"extra":1})");
    StateStore bad(lapilli::fs::from_utf8(dir.file("bad.json")));
    LAPILLI_CHECK_THROWS_AS(bad.initialize(1, "t"), sv::StateFileError);
    dir.write("old.json",
              R"({"version":1,"supervisor":{"pid":1,"started_at":"x"},"excubitor":{"kind":"excubitor-status","state":"stopped","desired_state":"stopped","pid":null,"restart_count":0,"last_exit_code":null,"last_signal":null,"last_error":null},"operations":[]})");
    StateStore old(lapilli::fs::from_utf8(dir.file("old.json")));
    old.initialize(2, "t");
    LAPILLI_CHECK_EQ((*old.excubitor_status())["last_startup_ms"], Json(nullptr));
}

LAPILLI_TEST("Dispatcher: daily update blocks changes, status stays available") {
    StateStore store("unused.json", memory_store());
    store.initialize(1, "t");
    std::atomic<int> restarts = 0;
    Host host = host_with([&](const std::string& action) {
        if (action == "restart") restarts += 1;
        return status("running");
    });
    host.daily_update_active = [] { return true; };
    Dispatcher dispatcher(store, host);
    dispatcher.mark_ready();
    dispatcher.mark_catalog_ready();
    LAPILLI_CHECK_EQ(dispatcher.dispatch(excubitor_request("daily", "restart", "execute")).response["ok"], Json(false));
    LAPILLI_CHECK_EQ(restarts.load(), 0);
    const Dispatch read = dispatcher.dispatch(excubitor_request("daily", "status", "execute"));
    LAPILLI_CHECK_EQ(read.response["payload"]["state"], Json("running"));
}

LAPILLI_TEST("Dispatcher: a concurrently committed deferred operation runs once") {
    StateStore store("unused.json", memory_store());
    store.initialize(1, "t");
    std::atomic<int> restarts = 0;
    Dispatcher dispatcher(store, host_with([&](const std::string&) {
                              restarts += 1;
                              return status("running");
                          }));
    dispatcher.mark_ready();
    const Dispatch prepared = dispatcher.dispatch(excubitor_request("same", "restart", "prepare"));
    LAPILLI_CHECK_EQ(prepared.response["state"], Json("accepted"));
    LAPILLI_CHECK(!prepared.after_reply);
    auto first = std::async(std::launch::async, [&] { return dispatcher.dispatch(excubitor_request("same", "restart", "commit")); });
    auto retry = std::async(std::launch::async, [&] { return dispatcher.dispatch(excubitor_request("same", "restart", "commit")); });
    const Dispatch a = first.get();
    const Dispatch b = retry.get();
    std::thread run_a(a.after_reply);
    std::thread run_b(b.after_reply);
    run_a.join();
    run_b.join();
    LAPILLI_CHECK_EQ(restarts.load(), 1);
    const Dispatch completed = dispatcher.dispatch(excubitor_request("same", "restart", "commit"));
    LAPILLI_CHECK_EQ(completed.response["state"], Json("completed"));
    LAPILLI_CHECK(!completed.after_reply);
}

LAPILLI_TEST("Dispatcher: execute waits, status writes no history, persistence failure keeps the result") {
    int writes = 0;
    StateStoreOptions options;
    options.persist = [&](const Json&) {
        writes += 1;
        if (writes == 5) throw std::runtime_error("disk full");
    };
    StateStore store("unused.json", options);
    store.initialize(1, "t");  // write 1
    Dispatcher dispatcher(store, host_with([](const std::string&) { return status("running"); }));
    dispatcher.mark_ready();
    const Dispatch restart = dispatcher.dispatch(excubitor_request("exec", "restart", "execute"));  // writes 2, 3
    LAPILLI_CHECK_EQ(restart.response["state"], Json("completed"));
    LAPILLI_CHECK(!restart.after_reply);
    const Dispatch read = dispatcher.dispatch(excubitor_request("read-only", "status", "execute"));
    LAPILLI_CHECK_EQ(read.response["payload"], status("running"));
    LAPILLI_CHECK_EQ(writes, 3);
    const Dispatch start = dispatcher.dispatch(excubitor_request("persist-fail", "start", "execute"));  // 4 accepted, 5 fails
    LAPILLI_CHECK_EQ(start.response["ok"], Json(true));
    LAPILLI_CHECK_EQ(start.response["payload"], status("running"));
}

LAPILLI_TEST("Dispatcher: Excubitor status is answered while a restart holds the queue") {
    StateStore store("unused.json", memory_store());
    store.initialize(1, "t");
    std::promise<void> started;
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    Dispatcher dispatcher(store, host_with([&](const std::string& action) {
                              if (action == "restart") {
                                  started.set_value();
                                  released.wait();
                                  return status("running");
                              }
                              return status("starting");
                          }));
    dispatcher.mark_ready();
    auto restart = std::async(std::launch::async,
                              [&] { return dispatcher.dispatch(excubitor_request("blocking", "restart", "execute")); });
    started.get_future().wait();
    const Dispatch snapshot = dispatcher.dispatch(excubitor_request("during", "status", "execute"));
    LAPILLI_CHECK_EQ(snapshot.response["payload"]["state"], Json("starting"));
    LAPILLI_CHECK(!dispatcher.drain_for(20ms));
    release.set_value();
    LAPILLI_CHECK_EQ(restart.get().response["payload"]["state"], Json("running"));
    LAPILLI_CHECK(dispatcher.drain_for(1s));
}

LAPILLI_TEST("Dispatcher: an emergency does not wait behind the service's own build, other operations do") {
    StateStore store("unused.json", memory_store());
    store.initialize(1, "t");
    std::promise<void> building;
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    std::atomic<bool> stopped = false;
    Host host = host_with([](const std::string&) { return status("running"); });
    host.execute_service = [&](const Request& request) {
        if (request.action == "restart") {
            building.set_value();
            released.wait();
        }
        if (request.action == "stop") stopped = true;
        return sv::completed_response(request.operation_id, Json{{"kind", "service-status"}});
    };
    Dispatcher dispatcher(store, host);
    dispatcher.mark_ready();
    dispatcher.mark_catalog_ready();
    const auto ask = [&dispatcher](const std::string& action) {
        Request request = excubitor_request("op-" + action, action, "execute");
        request.target_kind = "service";
        request.code = "web";
        return dispatcher.dispatch(request);
    };
    auto restart = std::async(std::launch::async, ask, "restart");
    building.get_future().wait();
    auto stop = std::async(std::launch::async, ask, "stop");
    auto killed = std::async(std::launch::async, ask, "kill-port");
    const bool answered = killed.wait_for(1s) == std::future_status::ready;
    const bool waited = !stopped;
    release.set_value();
    LAPILLI_CHECK(answered);
    LAPILLI_CHECK(waited);
    LAPILLI_CHECK_EQ(killed.get().response["state"], Json("completed"));
    LAPILLI_CHECK_EQ(restart.get().response["state"], Json("completed"));
    LAPILLI_CHECK_EQ(stop.get().response["state"], Json("completed"));
    LAPILLI_CHECK(dispatcher.drain_for(1s));
}

LAPILLI_TEST("Dispatcher: operation id reuse, unsupported phases and closing") {
    StateStore store("unused.json", memory_store());
    store.initialize(1, "t");
    std::atomic<int> restarts = 0;
    Dispatcher dispatcher(store, host_with([&](const std::string&) {
                              restarts += 1;
                              return status("running");
                          }));
    dispatcher.mark_ready();
    dispatcher.mark_catalog_ready();
    dispatcher.dispatch(excubitor_request("phase", "restart", "prepare"));
    LAPILLI_CHECK_EQ(dispatcher.dispatch(excubitor_request("phase", "restart", "execute")).response["error"]["code"],
                     Json("OPERATION_ID_CONFLICT"));
    LAPILLI_CHECK_EQ(dispatcher.dispatch(excubitor_request("start-prepare", "start", "prepare")).response["error"]["code"],
                     Json("PREPARE_NOT_SUPPORTED"));
    LAPILLI_CHECK_EQ(dispatcher.dispatch(excubitor_request("unknown", "restart", "commit")).response["error"]["code"],
                     Json("OPERATION_NOT_PREPARED"));
    Request service = excubitor_request("svc", "start", "execute");
    service.target_kind = "service";
    service.code = "demo";
    LAPILLI_CHECK_EQ(dispatcher.dispatch(service).response["state"], Json("completed"));
    LAPILLI_CHECK_EQ(dispatcher.dispatch(service).response["state"], Json("completed"));  // replayed

    dispatcher.dispatch(excubitor_request("deferred-close", "restart", "prepare"));
    const Dispatch committed = dispatcher.dispatch(excubitor_request("deferred-close", "restart", "commit"));
    dispatcher.begin_close();
    committed.after_reply();
    LAPILLI_CHECK_EQ(restarts.load(), 0);
    LAPILLI_CHECK_EQ(dispatcher.dispatch(excubitor_request("late", "status", "execute")).response["error"]["code"],
                     Json("SUPERVISOR_CLOSING"));
}

LAPILLI_TEST("Dispatcher: a startup failure is reported to every request") {
    StateStore store("unused.json", memory_store());
    store.initialize(1, "t");
    Dispatcher dispatcher(store, host_with([](const std::string&) { return status("running"); }));
    auto waiting = std::async(std::launch::async,
                              [&] { return dispatcher.dispatch(excubitor_request("early", "status", "execute")); });
    std::this_thread::sleep_for(20ms);
    dispatcher.fail_startup("database is locked");
    const Json response = waiting.get().response;
    LAPILLI_CHECK_EQ(response["error"]["code"], Json("SUPERVISOR_START_FAILED"));
    LAPILLI_CHECK_EQ(response["error"]["message"], Json("database is locked"));
}
