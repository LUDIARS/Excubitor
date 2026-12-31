// Domain: local-control
#include "local_control/service_adapter.hpp"

#include "common/json_fields.hpp"

#include <lapilli/text.hpp>

namespace excubitor::local_control {
namespace {

const char* failure_kind(const std::string& message) { return is_unavailable(message) ? "unavailable" : "invalid_response"; }

std::string error_code_of(const Json& response) {
    const Json* error = fields::member(response, "error");
    return error == nullptr ? std::string() : fields::text_or_empty(*error, "code");
}

} // namespace

ServiceAdapter::ServiceAdapter(Requester request)
    : request_(request ? std::move(request)
                       : [](const RequestInput& input, const ClientOptions& options) {
                           if (!input.built) return request_local_control(input, options);
                           // Only version 2 takes `build`.
                           const Json reply = request_service_units({random_uuid(), input.target.code, input.action, input.actor, true}, [](const Json&) {}, options);
                           if (!error_code_of(reply).empty()) return reply;
                           return Json{{"payload", {{"kind", "control-result"}, {"value", {{"ok", reply.value("state", "") == "completed"}}}}}};
                       }) {}

bool is_unavailable(const std::string& message) {
    for (const char* code : {"ENOENT", "ECONNREFUSED", "EPIPE", "ENXIO"}) {
        // "connect ENOENT <endpoint>": the errno is the second word.
        const auto space = message.find(' ');
        if (space != std::string::npos && message.compare(space + 1, std::string(code).size(), code) == 0) return true;
    }
    const std::string lower = lapilli::text::ascii_lower(message);
    if (lower.find("timed out") != std::string::npos || lower.find("closed before a response") != std::string::npos) return true;
    const auto pipe = lower.find("pipe");
    return pipe != std::string::npos && lower.find("busy", pipe) != std::string::npos;
}

std::optional<Json> payload_of(const Json& response, const char* kind) {
    const Json* payload = fields::member(response, "payload");
    if (payload == nullptr || fields::text_or_empty(*payload, "kind") != kind) return std::nullopt;
    return *payload;
}

std::optional<std::string> error_message_of(const Json& response) {
    const Json* error = fields::member(response, "error");
    return error == nullptr ? std::nullopt : fields::text(*error, "message");
}

Json ServiceAdapter::control(const std::string& code, const std::string& action, const std::string& actor, bool built) const {
    const auto failure = [&](const std::string& message, const char* kind) {
        Json out = Json::object();
        out["ok"] = false;
        out["stdout"] = "";
        out["stderr"] = message;
        out["exit_code"] = -1;
        out["command"] = "excubitorctl service " + code + " " + action;
        out["local_control_error"] = kind;
        return out;
    };
    try {
        RequestInput input;
        input.target = Target::service(code);
        input.action = action;
        input.actor = actor;
        input.built = built;
        Json response = request_(input, {});
        if (built && error_code_of(response) == "INVALID_REQUEST") {
            // A supervisor from before `build` refuses the request without doing anything: one build too many, then.
            input.built = false;
            response = request_(input, {});
        }
        if (const auto payload = payload_of(response, "control-result")) return (*payload)["value"];
        return failure(error_message_of(response).value_or("local-control returned no service result"), "invalid_response");
    } catch (const std::exception& error) {
        return failure(error.what(), failure_kind(error.what()));
    }
}

Json ServiceAdapter::emergency(const std::string& code, const std::string& action, const std::string& actor,
                               const std::optional<double>& port, const std::optional<std::string>& prompt) const {
    const auto failure = [&](const std::string& message, const char* kind) {
        Json out = Json::object();
        out["ok"] = false;
        out["action"] = action;
        out["code"] = code;
        out["port"] = nullptr;
        out["pids"] = Json::array();
        out["stdout"] = "";
        out["stderr"] = message;
        out["local_control_error"] = kind;
        return out;
    };
    try {
        RequestInput input;
        input.target = Target::service(code);
        input.action = action;
        input.actor = actor;
        input.port = port;
        input.prompt = prompt;
        const Json response = request_(input, {});
        if (const auto payload = payload_of(response, "emergency-result")) return (*payload)["value"];
        return failure(error_message_of(response).value_or("local-control returned no emergency result"), "invalid_response");
    } catch (const std::exception& error) {
        return failure(error.what(), failure_kind(error.what()));
    }
}

Json ServiceAdapter::excubitor_status(const ClientOptions& options) const {
    RequestInput input;
    input.target = Target::excubitor();
    input.action = "status";
    input.actor = "excubitor-api";
    const Json response = request_(input, options);
    if (auto payload = payload_of(response, "excubitor-status")) return *payload;
    throw std::runtime_error(error_message_of(response).value_or("local-control returned no Excubitor status"));
}

} // namespace excubitor::local_control
