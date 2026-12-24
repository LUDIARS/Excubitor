// Domain: local-control
// Expected strings recorded from src/local-control/protocol.ts (zod 3.25, Node v22).
#include "lapilli/test/check.hpp"
#include "local_control/protocol.hpp"

using namespace excubitor::local_control;
using lapilli::json::parse;
using lapilli::json::stringify;

namespace {

std::string canonical(const std::string& text) { return stringify(canonical_response(parse(text))); }

std::string request_error(RequestInput input) {
    try {
        build_request(input);
        return "accepted";
    } catch (const RequestValidationError& error) {
        return error.what();
    }
}

RequestInput input(Target target, std::string action, std::optional<double> port = std::nullopt) {
    RequestInput value;
    value.operation_id = "a";
    value.target = std::move(target);
    value.action = std::move(action);
    value.actor = "excubitorctl";
    value.port = port;
    return value;
}

} // namespace

LAPILLI_TEST("response keys follow the schema order and defaults are filled") {
    LAPILLI_CHECK_EQ(
        canonical(R"({"payload":{"pid":1,"kind":"excubitor-status","restart_count":0,"state":"running","desired_state":"running","last_exit_code":null,"last_signal":null,"last_error":null},"state":"completed","ok":true,"operation_id":"x","protocol_version":1})"),
        std::string(R"({"protocol_version":1,"operation_id":"x","ok":true,"state":"completed","payload":{"kind":"excubitor-status","state":"running","desired_state":"running","pid":1,"restart_count":0,"last_exit_code":null,"last_signal":null,"last_error":null,"instance_token":null,"last_startup_ms":null}})"));
}

LAPILLI_TEST("each payload kind round-trips") {
    const std::string control =
        R"({"protocol_version":1,"operation_id":"o","ok":false,"state":"failed","payload":{"kind":"control-result","value":{"ok":false,"stdout":"","stderr":"boom","exit_code":3,"command":"x","stderr_truncated":true}},"error":{"code":"CONTROL_FAILED","message":"boom"}})";
    LAPILLI_CHECK_EQ(canonical(control), control);
    const std::string emergency =
        R"({"protocol_version":1,"operation_id":"o","ok":true,"state":"completed","payload":{"kind":"emergency-result","value":{"ok":true,"action":"kill-port","code":"demo","port":17332,"pids":[10,11],"stdout":"killed","stderr":""}}})";
    LAPILLI_CHECK_EQ(canonical(emergency), emergency);
    const std::string service =
        R"({"protocol_version":1,"operation_id":"o","ok":true,"state":"completed","payload":{"kind":"service-status","code":"demo","runtime":"node","state":"stopped","running":false,"pid":null}})";
    LAPILLI_CHECK_EQ(canonical(service), service);
    const std::string accepted =
        R"({"protocol_version":1,"operation_id":"o","ok":true,"state":"accepted","payload":{"kind":"accepted","deferred":true,"target_key":"service:demo"}})";
    LAPILLI_CHECK_EQ(canonical(accepted), accepted);
    const std::string bare = R"({"protocol_version":1,"operation_id":"o","ok":true,"state":"completed"})";
    LAPILLI_CHECK_EQ(canonical(bare), bare);
}

LAPILLI_TEST("responses zod refuses are refused") {
    LAPILLI_CHECK_THROWS_AS(canonical(R"({"protocol_version":1,"operation_id":"o","ok":true,"state":"completed","extra":1})"),
                            ResponseValidationError);
    LAPILLI_CHECK_THROWS_AS(canonical(R"({"protocol_version":2,"operation_id":"o","ok":true,"state":"completed"})"),
                            ResponseValidationError);
    LAPILLI_CHECK_THROWS_AS(canonical(R"({"protocol_version":1,"operation_id":"o","ok":false,"state":"completed"})"),
                            ResponseValidationError);
    LAPILLI_CHECK_THROWS_AS(canonical(R"({"protocol_version":1,"operation_id":"o","ok":false,"state":"failed"})"),
                            ResponseValidationError);
    LAPILLI_CHECK_THROWS_AS(
        canonical(R"({"protocol_version":1,"operation_id":"o","ok":true,"state":"completed","payload":{"kind":"service-status","code":"d","runtime":"n","state":"stopped","running":null,"pid":0}})"),
        ResponseValidationError);
    LAPILLI_CHECK_THROWS_AS(
        canonical(R"({"protocol_version":1,"operation_id":"o","ok":true,"state":"completed","payload":{"kind":"service-status","code":"d","runtime":"n","state":"stopped","running":null,"pid":1.5}})"),
        ResponseValidationError);
    LAPILLI_CHECK_THROWS_AS(canonical(R"([1])"), ResponseValidationError);
}

LAPILLI_TEST("request JSON follows the schema order") {
    LAPILLI_CHECK_EQ(stringify(build_request(input(Target::service("demo"), "kill-port", 17332))),
                     std::string(R"({"protocol_version":1,"operation_id":"a","target":{"kind":"service","code":"demo"},"action":"kill-port","actor":"excubitorctl","dispatch":"execute","parameters":{"port":17332}})"));
    LAPILLI_CHECK_EQ(stringify(build_request(input(Target::excubitor(), "status"))),
                     std::string(R"({"protocol_version":1,"operation_id":"a","target":{"kind":"excubitor"},"action":"status","actor":"excubitorctl","dispatch":"execute"})"));
}

LAPILLI_TEST("a restart after the caller's own build says so, and nothing else may") {
    auto built = input(Target::service("demo"), "restart");
    built.built = true;
    LAPILLI_CHECK_EQ(stringify(build_request(built)),
                     std::string(R"({"protocol_version":1,"operation_id":"a","target":{"kind":"service","code":"demo"},"action":"restart","actor":"excubitorctl","dispatch":"execute","parameters":{"build":"never"}})"));
    built.action = "stop";
    LAPILLI_CHECK(request_error(built).find("build is supported only for service start and restart") != std::string::npos);
    built.action = "restart";
    built.target = Target::excubitor();
    LAPILLI_CHECK(request_error(built).find("build is supported only for service start and restart") != std::string::npos);
}

LAPILLI_TEST("request refusals carry zod's message") {
    LAPILLI_CHECK_EQ(request_error(input(Target::service("demo"), "start", 5)),
                     std::string("[\n  {\n    \"code\": \"custom\",\n    \"message\": \"parameters are supported only for emergency actions\",\n    \"path\": []\n  }\n]"));
    LAPILLI_CHECK_EQ(request_error(input(Target::excubitor(), "kill-port", 5)),
                     std::string("[\n  {\n    \"code\": \"custom\",\n    \"message\": \"emergency actions require a service target\",\n    \"path\": []\n  }\n]"));
    LAPILLI_CHECK_EQ(request_error(input(Target::service(""), "kill-port")),
                     std::string("[\n  {\n    \"code\": \"too_small\",\n    \"minimum\": 1,\n    \"type\": \"string\",\n    \"inclusive\": true,\n    \"exact\": false,\n    \"message\": \"String must contain at least 1 character(s)\",\n    \"path\": [\n      \"target\",\n      \"code\"\n    ]\n  }\n]"));
    LAPILLI_CHECK_EQ(request_error(input(Target::service(std::string(129, 'x')), "start", 5)),
                     std::string("[\n  {\n    \"code\": \"too_big\",\n    \"maximum\": 128,\n    \"type\": \"string\",\n    \"inclusive\": true,\n    \"exact\": false,\n    \"message\": \"String must contain at most 128 character(s)\",\n    \"path\": [\n      \"target\",\n      \"code\"\n    ]\n  },\n  {\n    \"code\": \"custom\",\n    \"message\": \"parameters are supported only for emergency actions\",\n    \"path\": []\n  }\n]"));
}

LAPILLI_TEST("render matches renderResponse") {
    auto render = [](const std::string& text) { return render_response(canonical_response(parse(text))); };
    LAPILLI_CHECK_EQ(render(R"({"protocol_version":1,"operation_id":"o","ok":true,"state":"completed","payload":{"kind":"service-status","code":"demo","runtime":"node","state":"running","running":true,"pid":42}})"),
                     std::string("demo: running pid=42"));
    LAPILLI_CHECK_EQ(render(R"({"protocol_version":1,"operation_id":"o","ok":true,"state":"completed","payload":{"kind":"excubitor-status","state":"stopped","desired_state":"stopped","pid":null,"restart_count":0,"last_exit_code":null,"last_signal":null,"last_error":null}})"),
                     std::string("excubitor: stopped"));
    LAPILLI_CHECK_EQ(render(R"({"protocol_version":1,"operation_id":"o","ok":true,"state":"completed","payload":{"kind":"control-result","value":{"ok":true,"stdout":"","stderr":"","exit_code":0,"command":"c","command_truncated":true}}})"),
                     std::string("ok\n[local-control output truncated]"));
    LAPILLI_CHECK_EQ(render(R"({"protocol_version":1,"operation_id":"o","ok":false,"state":"failed","payload":{"kind":"emergency-result","value":{"ok":false,"action":"kill-port","code":"d","port":null,"pids":[],"stdout":"","stderr":""}},"error":{"code":"E","message":"m"}})"),
                     std::string("emergency action failed"));
    LAPILLI_CHECK_EQ(render(R"({"protocol_version":1,"operation_id":"op1","ok":true,"state":"accepted","payload":{"kind":"accepted","deferred":true,"target_key":"excubitor"}})"),
                     std::string("op1: accepted (excubitor)"));
    LAPILLI_CHECK_EQ(render(R"({"protocol_version":1,"operation_id":"op1","ok":false,"state":"failed","error":{"code":"E","message":"nope"}})"),
                     std::string("nope"));
    LAPILLI_CHECK_EQ(render(R"({"protocol_version":1,"operation_id":"op1","ok":true,"state":"completed"})"),
                     std::string("op1: completed"));
}
