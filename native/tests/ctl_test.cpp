// Domain: local-control
// run_excubitorctl() with injected dependencies (mirrors src/local-control/cli.test.ts).
#include "lapilli/test/check.hpp"
#include "local_control/ctl.hpp"

#include <stdexcept>

using namespace excubitor::local_control;

namespace {

struct Recorder {
    int ensures = 0;
    std::vector<RequestInput> requests;
    std::string response =
        R"({"protocol_version":1,"operation_id":"op","ok":true,"state":"completed","payload":{"kind":"service-status","code":"demo","runtime":"node","state":"stopped","running":false,"pid":null}})";
    std::string failure;

    CtlDependencies dependencies() {
        CtlDependencies value;
        value.ensure_supervisor = [this] { ++ensures; };
        value.request = [this](const RequestInput& input) {
            requests.push_back(input);
            if (!failure.empty()) throw std::runtime_error(failure);
            return canonical_response(lapilli::json::parse(response));
        };
        return value;
    }
};

} // namespace

LAPILLI_TEST("a mutation ensures the supervisor and prints one JSON line") {
    Recorder recorder;
    auto result = run_excubitorctl({"service", "demo", "start", "--json"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(result.exit_code, 0);
    LAPILLI_CHECK_EQ(recorder.ensures, 1);
    LAPILLI_CHECK_EQ(recorder.requests.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(recorder.requests[0].target.code, std::string("demo"));
    LAPILLI_CHECK_EQ(recorder.requests[0].action, std::string("start"));
    LAPILLI_CHECK_EQ(recorder.requests[0].actor, std::string("excubitorctl"));
    LAPILLI_CHECK(!recorder.requests[0].port);
    LAPILLI_CHECK_EQ(result.out, recorder.response + "\n");
    LAPILLI_CHECK_EQ(result.err, std::string());
}

LAPILLI_TEST("status and excubitor stop do not activate the supervisor") {
    Recorder recorder;
    run_excubitorctl({"service", "demo", "status", "--json"}, recorder.dependencies());
    run_excubitorctl({"excubitor", "stop"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(recorder.ensures, 0);
    run_excubitorctl({"excubitor", "restart"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(recorder.ensures, 1);
}

LAPILLI_TEST("--port is parsed as Number() and forwarded") {
    Recorder recorder;
    auto result = run_excubitorctl({"service", "demo", "kill-port", "--port=0x10", "--json"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(result.exit_code, 0);
    LAPILLI_CHECK(recorder.requests[0].port.has_value());
    LAPILLI_CHECK_EQ(*recorder.requests[0].port, 16.0);
}

LAPILLI_TEST("invalid port and usage errors exit 2 on stderr") {
    Recorder recorder;
    auto port = run_excubitorctl({"service", "demo", "start", "--port=70000"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(port.exit_code, 2);
    LAPILLI_CHECK_EQ(port.err, std::string("excubitorctl: --port must be an integer from 1 to 65535\n"));
    LAPILLI_CHECK_EQ(port.out, std::string());
    auto usage = run_excubitorctl({"service", "demo"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(usage.exit_code, 2);
    LAPILLI_CHECK(usage.err.rfind("Usage:\n", 0) == 0);
    auto empty_code = run_excubitorctl({"service", "", "start"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(empty_code.exit_code, 2);
    auto second_port = run_excubitorctl({"service", "d", "kill-port", "--port=1", "--port=2"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(second_port.exit_code, 2);
    LAPILLI_CHECK(recorder.requests.empty());
}

LAPILLI_TEST("client failures: JSON on stdout with --json, text on stderr otherwise") {
    Recorder recorder;
    recorder.failure = "endpoint unavailable";
    auto json = run_excubitorctl({"excubitor", "status", "--json"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(json.exit_code, 1);
    LAPILLI_CHECK_EQ(json.out, std::string(R"({"ok":false,"error":{"code":"CLIENT_ERROR","message":"endpoint unavailable"}})") + "\n");
    LAPILLI_CHECK_EQ(json.err, std::string());
    auto text = run_excubitorctl({"excubitor", "status"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(text.exit_code, 1);
    LAPILLI_CHECK_EQ(text.err, std::string("excubitorctl: endpoint unavailable\n"));
}

LAPILLI_TEST("a failed response exits 1") {
    Recorder recorder;
    recorder.response = R"({"protocol_version":1,"operation_id":"op","ok":false,"state":"failed","error":{"code":"UNKNOWN_SERVICE","message":"unknown service: x"}})";
    auto result = run_excubitorctl({"service", "x", "restart"}, recorder.dependencies());
    LAPILLI_CHECK_EQ(result.exit_code, 1);
    LAPILLI_CHECK_EQ(result.out, std::string("unknown service: x\n"));
}
