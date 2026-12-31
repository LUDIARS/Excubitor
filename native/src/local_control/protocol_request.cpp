// Domain: local-control
// build_request(): LocalControlRequestSchema.parse() for the requests the CLI builds.
#include "local_control/protocol.hpp"

#include "lapilli/js_math.hpp"
#include "lapilli/text.hpp"

#include <array>

namespace excubitor::local_control {
namespace {

constexpr std::array<std::string_view, 6> kActions = {"start", "stop", "restart", "status", "kill-port",
                                                      "claude-port-fix"};

Json string_length_issue(bool too_small, std::size_t bound, const Json& path) {
    Json issue = Json::object();
    issue["code"] = too_small ? "too_small" : "too_big";
    issue[too_small ? "minimum" : "maximum"] = bound;
    issue["type"] = "string";
    issue["inclusive"] = true;
    issue["exact"] = false;
    issue["message"] = std::string("String must contain ") + (too_small ? "at least " : "at most ") +
                       std::to_string(bound) + " character(s)";
    issue["path"] = path;
    return issue;
}

Json custom_issue(const char* message) {
    Json issue = Json::object();
    issue["code"] = "custom";
    issue["message"] = message;
    issue["path"] = Json::array();
    return issue;
}

void check_string_length(Json& issues, std::string_view value, std::size_t min, std::size_t max, const Json& path) {
    const std::size_t length = lapilli::text::js_length(value);
    if (length < min) issues.push_back(string_length_issue(true, min, path));
    if (length > max) issues.push_back(string_length_issue(false, max, path));
}

bool valid_operation_id(std::string_view id) {
    if (id.empty() || id.size() > 128) return false;
    for (char c : id) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '_' || c == ':' || c == '-';
        if (!ok) return false;
    }
    return true;
}

} // namespace

bool is_known_action(std::string_view action) noexcept {
    for (auto known : kActions) {
        if (known == action) return true;
    }
    return false;
}

bool is_emergency_action(std::string_view action) noexcept {
    return action == "kill-port" || action == "claude-port-fix";
}

std::string target_key(const Target& target) {
    return target.kind == Target::Kind::service ? "service:" + target.code : "excubitor";
}

Json build_request(const RequestInput& input) {
    Json issues = Json::array();
    if (!valid_operation_id(input.operation_id)) {
        throw RequestValidationError("local-control operation_id must match /^[A-Za-z0-9._:-]{1,128}$/");
    }
    if (!is_known_action(input.action)) {
        throw RequestValidationError("unknown local-control action: " + input.action);
    }
    if (input.target.kind == Target::Kind::service) {
        check_string_length(issues, input.target.code, 1, 128, Json::array({"target", "code"}));
    }
    check_string_length(issues, input.actor, 1, 256, Json::array({"actor"}));
    if (input.port) {
        const double port = *input.port;
        if (!lapilli::js_math::js_is_integer(port) || port < 1 || port > 65535) {
            throw RequestValidationError("local-control parameters.port must be an integer from 1 to 65535");
        }
    }
    // superRefine runs on a dirty (but not aborted) object, so its issues follow the field issues.
    const bool emergency = is_emergency_action(input.action);
    if (input.target.kind == Target::Kind::excubitor && emergency) {
        issues.push_back(custom_issue("emergency actions require a service target"));
    }
    if (!emergency && input.port) {
        issues.push_back(custom_issue("parameters are supported only for emergency actions"));
    }
    if (!issues.empty()) throw RequestValidationError(lapilli::json::stringify(issues, 2));

    Json request = Json::object();
    request["protocol_version"] = kProtocolVersion;
    request["operation_id"] = input.operation_id;
    Json target = Json::object();
    if (input.target.kind == Target::Kind::service) {
        target["kind"] = "service";
        target["code"] = input.target.code;
    } else {
        target["kind"] = "excubitor";
    }
    request["target"] = std::move(target);
    request["action"] = input.action;
    request["actor"] = input.actor;
    request["dispatch"] = input.dispatch;
    if (input.port) {
        Json parameters = Json::object();
        parameters["port"] = static_cast<long long>(*input.port);
        request["parameters"] = std::move(parameters);
    }
    return request;
}

} // namespace excubitor::local_control
