// Domain: local-control
// @spec Local control operations and test plan
// render_response(): the non-JSON output of excubitorctl (renderResponse in cli.ts).
#include "local_control/protocol.hpp"

namespace excubitor::local_control {
namespace {

bool flag(const Json& object, const char* key) {
    return object.contains(key) && object.at(key).is_boolean() && object.at(key).get<bool>();
}

std::string text_or(const Json& object, const char* key, const char* fallback) {
    const std::string value = object.value(key, std::string());
    return value.empty() ? std::string(fallback) : value;
}

/** ` pid=<n>` when pid is truthy (a positive number). */
std::string pid_suffix(const Json& payload) {
    const Json& pid = payload.at("pid");
    if (pid.is_null() || lapilli::json::js_number_value(pid) == 0) return std::string();
    return " pid=" + lapilli::json::stringify(pid);
}

std::string with_truncation(std::string output, bool truncated) {
    return truncated ? output + "\n[local-control output truncated]" : output;
}

} // namespace

std::string render_response(const Json& response) {
    if (response.contains("payload")) {
        const Json& payload = response.at("payload");
        const std::string kind = payload.at("kind").get<std::string>();
        if (kind == "control-result") {
            const Json& result = payload.at("value");
            const bool ok = result.at("ok").get<bool>();
            std::string output = ok ? text_or(result, "stdout", "ok") : text_or(result, "stderr", "control failed");
            return with_truncation(std::move(output), flag(result, "stdout_truncated") ||
                                                          flag(result, "stderr_truncated") ||
                                                          flag(result, "command_truncated"));
        }
        if (kind == "service-status") {
            return payload.at("code").get<std::string>() + ": " + payload.at("state").get<std::string>() +
                   pid_suffix(payload);
        }
        if (kind == "excubitor-status") {
            return "excubitor: " + payload.at("state").get<std::string>() + pid_suffix(payload);
        }
        if (kind == "emergency-result") {
            const Json& result = payload.at("value");
            const bool ok = result.at("ok").get<bool>();
            std::string output =
                ok ? text_or(result, "stdout", "ok") : text_or(result, "stderr", "emergency action failed");
            return with_truncation(std::move(output), flag(result, "stdout_truncated") ||
                                                          flag(result, "stderr_truncated") ||
                                                          flag(result, "prompt_truncated"));
        }
        if (kind == "accepted") {
            return response.at("operation_id").get<std::string>() + ": accepted (" +
                   payload.at("target_key").get<std::string>() + ")";
        }
    }
    if (response.contains("error")) return response.at("error").at("message").get<std::string>();
    return response.at("operation_id").get<std::string>() + ": " + response.at("state").get<std::string>();
}

} // namespace excubitor::local_control
