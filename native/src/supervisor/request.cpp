// Domain: local-control
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
#include "supervisor/request.hpp"

#include "lapilli/text.hpp"

#include <array>
#include <cmath>
#include <string_view>
#include <vector>

namespace excubitor::supervisor {
namespace {

constexpr std::array<std::string_view, 6> kActions = {"start",  "stop",      "restart",
                                                      "status", "kill-port", "claude-port-fix"};
constexpr std::array<std::string_view, 3> kDispatchModes = {"execute", "prepare", "commit"};
constexpr std::array<std::string_view, 2> kBuildModes = {"auto", "never"};

/** zod's getParsedType names for JSON values. */
std::string parsed_type(const Json& value) {
    if (value.is_null()) return "null";
    if (value.is_boolean()) return "boolean";
    if (value.is_number()) return "number";
    if (value.is_string()) return "string";
    if (value.is_array()) return "array";
    return "object";
}

template <std::size_t N>
std::string join_values(const std::array<std::string_view, N>& values) {
    std::string joined;
    for (std::string_view value : values) {
        if (!joined.empty()) joined += " | ";
        joined += "'" + std::string(value) + "'";
    }
    return joined;
}

/** Collects issues in zod's order; only the first one is reported. */
class Issues {
public:
    void add(std::string message) {
        if (!first_) first_ = std::move(message);
    }
    [[nodiscard]] bool any() const { return first_.has_value(); }
    [[nodiscard]] std::string first() const { return *first_; }
    /** An invalid type or literal aborts the object, so refinements do not run. */
    void abort() { aborted_ = true; }
    [[nodiscard]] bool aborted() const { return aborted_; }

private:
    std::optional<std::string> first_;
    bool aborted_ = false;
};

const Json* member(const Json& object, const char* key) {
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &*found;
}

void unrecognized_keys(const Json& object, std::initializer_list<std::string_view> known, Issues& issues) {
    std::string keys;
    for (const auto& [key, value] : object.items()) {
        (void)value;
        bool found = false;
        for (std::string_view name : known) found = found || key == name;
        if (found) continue;
        if (!keys.empty()) keys += ", ";
        keys += "'" + key + "'";
    }
    if (!keys.empty()) issues.add("Unrecognized key(s) in object: " + keys);
}

/** z.string() with optional min / max (UTF-16 length) and the operation-id pattern. */
std::optional<std::string> check_string(const Json* value, std::size_t min, std::size_t max, bool operation_id,
                                        Issues& issues) {
    if (value == nullptr) {
        issues.add("Required");
        issues.abort();
        return std::nullopt;
    }
    if (!value->is_string()) {
        issues.add("Expected string, received " + parsed_type(*value));
        issues.abort();
        return std::nullopt;
    }
    std::string text = value->get<std::string>();
    const std::size_t length = lapilli::text::js_length(text);
    if (length < min) issues.add("String must contain at least " + std::to_string(min) + " character(s)");
    if (length > max) issues.add("String must contain at most " + std::to_string(max) + " character(s)");
    if (operation_id) {
        bool matches = !text.empty();
        for (char ch : text) {
            const bool allowed = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                                 ch == '.' || ch == '_' || ch == ':' || ch == '-';
            matches = matches && allowed;
        }
        if (!matches) issues.add("Invalid");
    }
    return text;
}

template <std::size_t N>
std::optional<std::string> check_enum(const Json* value, const std::array<std::string_view, N>& options,
                                      Issues& issues) {
    if (value == nullptr) {
        issues.add("Required");
        issues.abort();
        return std::nullopt;
    }
    if (!value->is_string()) {
        issues.add("Expected " + join_values(options) + ", received " + parsed_type(*value));
        issues.abort();
        return std::nullopt;
    }
    std::string text = value->get<std::string>();
    for (std::string_view option : options) {
        if (text == option) return text;
    }
    issues.add("Invalid enum value. Expected " + join_values(options) + ", received '" + text + "'");
    issues.abort();
    return std::nullopt;
}

void check_target(const Json* value, Request& request, Issues& issues) {
    if (value == nullptr || !value->is_object()) {
        issues.add(value == nullptr ? "Required" : "Expected object, received " + parsed_type(*value));
        issues.abort();
        return;
    }
    const Json* kind = member(*value, "kind");
    const std::string kind_text = kind != nullptr && kind->is_string() ? kind->get<std::string>() : "";
    if (kind_text != "service" && kind_text != "excubitor") {
        issues.add("Invalid discriminator value. Expected 'service' | 'excubitor'");
        issues.abort();
        return;
    }
    request.target_kind = kind_text;
    if (kind_text == "service") {
        if (auto code = check_string(member(*value, "code"), 1, 128, false, issues)) request.code = *code;
        unrecognized_keys(*value, {"kind", "code"}, issues);
    } else {
        unrecognized_keys(*value, {"kind"}, issues);
    }
}

void check_port(const Json& port, Issues& issues) {
    if (!port.is_number()) {
        issues.add("Expected number, received " + parsed_type(port));
        issues.abort();
        return;
    }
    const double number = port.get<double>();
    // .int() is a check (the object becomes dirty, not aborted), like .min() / .max().
    if (std::floor(number) != number) issues.add("Expected integer, received float");
    if (number < 1) issues.add("Number must be greater than or equal to 1");
    if (number > 65535) issues.add("Number must be less than or equal to 65535");
}

void check_parameters(const Json* value, Request& request, Issues& issues) {
    if (value == nullptr) return;
    if (!value->is_object()) {
        issues.add("Expected object, received " + parsed_type(*value));
        issues.abort();
        return;
    }
    if (const Json* port = member(*value, "port")) check_port(*port, issues);
    if (const Json* prompt = member(*value, "prompt")) check_string(prompt, 0, 4096, false, issues);
    if (const Json* build = member(*value, "build")) (void)check_enum(build, kBuildModes, issues);
    unrecognized_keys(*value, {"port", "prompt", "build"}, issues);
    request.parameters = *value;
}

} // namespace

bool Request::built() const {
    const Json* build = parameters.is_object() ? member(parameters, "build") : nullptr;
    return build != nullptr && *build == "never";
}

std::string Request::target_key() const { return is_service() ? "service:" + code : "excubitor"; }

std::variant<Request, std::string> parse_request(const Json& value) {
    if (!value.is_object()) return "Expected object, received " + parsed_type(value);
    Request request;
    Issues issues;
    const Json* version = member(value, "protocol_version");
    if (version == nullptr || !version->is_number() || (version->get<double>() != kProtocolVersion && version->get<double>() != kUnitProtocolVersion)) {
        issues.add("Invalid literal value, expected 1");
        issues.abort();
    } else {
        request.version = version->get<double>() == kUnitProtocolVersion ? kUnitProtocolVersion : kProtocolVersion;
    }
    if (auto id = check_string(member(value, "operation_id"), 1, 128, true, issues)) request.operation_id = *id;
    check_target(member(value, "target"), request, issues);
    // Keep the public CLI action set and its validation messages unchanged.
    const bool daily=value.contains("action") && value.at("action")=="daily-save";
    const bool logs=value.contains("action") && value.at("action")=="process-log-read";
    const bool settings=value.contains("action") && value.at("action")=="service-settings";
    if (settings) request.action="service-settings";
    else if (logs) request.action="process-log-read";
    else if (daily) request.action="daily-save";
    else if (auto action = check_enum(member(value, "action"), kActions, issues)) request.action = *action;
    if (auto actor = check_string(member(value, "actor"), 1, 256, false, issues)) request.actor = *actor;
    if (const Json* dispatch = member(value, "dispatch")) {
        if (auto mode = check_enum(dispatch, kDispatchModes, issues)) request.dispatch = *mode;
    }
    if (logs && (!request.is_service() || request.dispatch!="execute" ||
                 request.actor!="local-admin-ui" || value.contains("parameters")))
        return "invalid log request";
    if (settings) {
        auto* body=member(value,"parameters");
        if (request.version!=1 || !request.is_service() || request.dispatch!="execute" ||
            request.actor!="settings" || !body || !body->is_object() || body->dump().size()>49152 ||
            !body->contains("token") || !body->at("token").is_string() || !body->contains("op") ||
            !body->at("op").is_string()) return "invalid settings request";
        request.parameters=*body;
    } else if (daily) {
        const auto* p=member(value,"parameters");
        if (request.target_kind!="excubitor" || request.dispatch!="execute" || request.actor!="local-admin-ui" ||
            !p || !p->is_object() || p->size()!=3 || !p->contains("enabled") || !p->at("enabled").is_boolean() ||
            !p->contains("time") || !p->at("time").is_string() || !p->contains("timezone") ||
            !p->at("timezone").is_string() || p->dump().size()>1024) return "invalid daily settings request";
        request.parameters=*p;
    } else check_parameters(member(value, "parameters"), request, issues);
    if (const auto* runtime = member(value, "runtime")) {
        if (request.version != kUnitProtocolVersion || !request.is_service() ||
            (request.action != "start" && request.action != "restart") ||
            !runtime->is_object() || runtime->size()!=3 || !runtime->contains("run") ||
            !runtime->contains("step") || !runtime->contains("env") ||
            !runtime->at("run").is_string() || !runtime->at("step").is_string() ||
            !runtime->at("env").is_object()) return "invalid runtime environment";
        request.runtime = *runtime;
    }
    unrecognized_keys(value, {"protocol_version", "operation_id", "target", "action", "actor", "dispatch", "parameters", "runtime"},
                      issues);
    if (!issues.aborted()) {
        const bool emergency = request.is_emergency();
        const bool lifecycle = request.action == "start" || request.action == "stop" || request.action == "restart";
        if (request.version == kUnitProtocolVersion && !(request.is_service() && lifecycle && request.dispatch == "execute")) {
            issues.add("protocol version 2 is for a service's start, stop and restart");
        }
        if (request.target_kind == "excubitor" && emergency) issues.add("emergency actions require a service target");
        const auto has = [&request](const char* key) { return !request.parameters.is_null() && request.parameters.contains(key); };
        if (!settings && !daily && !emergency && !request.parameters.is_null() && (has("port") || has("prompt") || !has("build"))) {
            issues.add("parameters are supported only for emergency actions");
        }
        if (has("build") && !(request.version == kUnitProtocolVersion && request.is_service() && (request.action == "start" || request.action == "restart"))) {
            issues.add("build is supported only for service start and restart");
        }
    }
    if (issues.any()) return issues.first();
    return request;
}

std::string read_operation_id(const Json& value) {
    if (!value.is_object()) return "invalid";
    const Json* id = member(value, "operation_id");
    if (id != nullptr && id->is_string() && !id->get<std::string>().empty()) return id->get<std::string>();
    return "invalid";
}

} // namespace excubitor::supervisor
