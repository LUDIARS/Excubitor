// Domain: local-control
// canonical_response(): LocalControlResponseSchema.parse() — validation of every field the
// schema declares, strict objects, and the output rebuilt in schema key order with defaults.
#include "local_control/protocol.hpp"
#include "common/local_redis.hpp"

#include "lapilli/js_math.hpp"
#include "lapilli/text.hpp"

#include <cmath>
#include <initializer_list>

namespace excubitor::local_control {
namespace {

class Reader {
public:
    Reader(const Json& value, std::string path) : value_(value), path_(std::move(path)) {}

    [[noreturn]] void fail(const std::string& field, const std::string& reason) const {
        const std::string where = field.empty() ? path_ : (path_.empty() ? field : path_ + "." + field);
        throw ResponseValidationError("invalid local-control response" +
                                      (where.empty() ? std::string() : " at " + where) + ": " + reason);
    }

    /** The value must be an object whose keys are all in `allowed` (zod .strict()). */
    void require_strict_object(std::initializer_list<std::string_view> allowed) const {
        if (!value_.is_object()) fail("", "expected object");
        for (const auto& item : value_.items()) {
            bool known = false;
            for (auto key : allowed) known = known || key == item.key();
            if (!known) fail("", "unrecognized key '" + item.key() + "'");
        }
    }

    [[nodiscard]] bool has(const char* key) const { return value_.contains(key); }

    [[nodiscard]] const Json& at(const char* key) const {
        if (!value_.contains(key)) fail(key, "required");
        return value_.at(key);
    }

    [[nodiscard]] Reader child(const char* key) const {
        return Reader(at(key), path_.empty() ? std::string(key) : path_ + "." + key);
    }

    [[nodiscard]] std::string string(const char* key, std::size_t min = 0, std::size_t max = SIZE_MAX) const {
        const Json& value = at(key);
        if (!value.is_string()) fail(key, "expected string");
        const std::string text = value.get<std::string>();
        const std::size_t length = lapilli::text::js_length(text);
        if (length < min) fail(key, "string too short");
        if (length > max) fail(key, "string too long");
        return text;
    }

    [[nodiscard]] Json nullable_string(const char* key) const {
        if (at(key).is_null()) return Json(nullptr);
        return Json(string(key));
    }

    [[nodiscard]] bool boolean(const char* key) const {
        const Json& value = at(key);
        if (!value.is_boolean()) fail(key, "expected boolean");
        return value.get<bool>();
    }

    [[nodiscard]] Json nullable_boolean(const char* key) const {
        if (at(key).is_null()) return Json(nullptr);
        return Json(boolean(key));
    }

    /** z.number().int() with optional bounds; returns the value as received (printed by stringify). */
    [[nodiscard]] Json integer(const char* key, std::optional<double> min = std::nullopt,
                               std::optional<double> max = std::nullopt, bool exclusive_min = false) const {
        const Json& value = at(key);
        check_integer(value, key, min, max, exclusive_min);
        return value;
    }

    [[nodiscard]] Json nullable_integer(const char* key, std::optional<double> min = std::nullopt,
                                        std::optional<double> max = std::nullopt, bool exclusive_min = false) const {
        if (at(key).is_null()) return Json(nullptr);
        return integer(key, min, max, exclusive_min);
    }

    void check_integer(const Json& value, const std::string& key, std::optional<double> min,
                       std::optional<double> max, bool exclusive_min) const {
        if (!value.is_number()) fail(key, "expected number");
        const double number = lapilli::json::js_number_value(value);
        if (!lapilli::js_math::js_is_integer(number)) fail(key, "expected integer");
        if (min && (exclusive_min ? number <= *min : number < *min)) fail(key, "number too small");
        if (max && number > *max) fail(key, "number too big");
    }

    [[nodiscard]] std::string one_of(const char* key, std::initializer_list<std::string_view> options) const {
        const std::string value = string(key);
        for (auto option : options) {
            if (option == value) return value;
        }
        fail(key, "invalid enum value '" + value + "'");
    }

    void literal(const char* key, const Json& expected) const {
        if (at(key) != expected) fail(key, "invalid literal value");
    }

    void absent(const char* key) const {
        if (has(key)) fail(key, "must be absent");
    }

    /** Copies an optional boolean flag when present. */
    void optional_boolean(Json& out, const char* key) const {
        if (has(key)) out[key] = boolean(key);
    }

    [[nodiscard]] const Json& value() const { return value_; }

private:
    const Json& value_;
    std::string path_;
};

Json control_result(const Reader& in) {
    in.require_strict_object({"ok", "stdout", "stderr", "exit_code", "command", "stdout_truncated",
                              "stderr_truncated", "command_truncated"});
    Json out = Json::object();
    out["ok"] = in.boolean("ok");
    out["stdout"] = in.string("stdout", 0, kOutputJsonBytes);
    out["stderr"] = in.string("stderr", 0, kOutputJsonBytes);
    out["exit_code"] = in.integer("exit_code");
    out["command"] = in.string("command", 0, kCommandJsonBytes);
    in.optional_boolean(out, "stdout_truncated");
    in.optional_boolean(out, "stderr_truncated");
    in.optional_boolean(out, "command_truncated");
    return out;
}

Json emergency_result(const Reader& in) {
    in.require_strict_object({"ok", "action", "code", "port", "pids", "stdout", "stderr", "prompt",
                              "stdout_truncated", "stderr_truncated", "prompt_truncated"});
    Json out = Json::object();
    out["ok"] = in.boolean("ok");
    out["action"] = in.one_of("action", {"kill-port", "claude-port-fix"});
    out["code"] = in.string("code", 1, 128);
    out["port"] = in.nullable_integer("port", 1, 65535);
    const Json& pids = in.at("pids");
    if (!pids.is_array()) in.fail("pids", "expected array");
    if (pids.size() > 128) in.fail("pids", "array too long");
    for (const Json& pid : pids) in.check_integer(pid, "pids", 0, std::nullopt, true);
    out["pids"] = pids;
    out["stdout"] = in.string("stdout", 0, kOutputJsonBytes);
    out["stderr"] = in.string("stderr", 0, kOutputJsonBytes);
    if (in.has("prompt")) out["prompt"] = in.string("prompt", 0, kCommandJsonBytes);
    in.optional_boolean(out, "stdout_truncated");
    in.optional_boolean(out, "stderr_truncated");
    in.optional_boolean(out, "prompt_truncated");
    return out;
}

Json service_status(const Reader& in) {
    if (in.string("code")==local_redis::code && in.string("runtime")=="native")
        in.require_strict_object({"kind", "code", "runtime", "state", "running", "pid", "health"});
    else in.require_strict_object({"kind", "code", "runtime", "state", "running", "pid"});
    Json out = Json::object();
    out["kind"] = "service-status";
    out["code"] = in.string("code");
    out["runtime"] = in.string("runtime");
    out["state"] = in.one_of("state", {"running", "stopped", "unknown"});
    out["running"] = in.nullable_boolean("running");
    if (in.has("health")) out["health"]=in.one_of("health", {"ready","stopped","unavailable"});
    out["pid"] = in.nullable_integer("pid", 0, std::nullopt, true);
    return out;
}

Json excubitor_status(const Reader& in) {
    in.require_strict_object({"kind", "state", "desired_state", "pid", "restart_count", "last_exit_code",
                              "last_signal", "last_error", "instance_token", "last_startup_ms"});
    Json out = Json::object();
    out["kind"] = "excubitor-status";
    out["state"] = in.one_of("state", {"stopped", "starting", "running", "stopping", "restarting", "crashed"});
    out["desired_state"] = in.one_of("desired_state", {"running", "stopped"});
    out["pid"] = in.nullable_integer("pid", 0, std::nullopt, true);
    out["restart_count"] = in.integer("restart_count", 0);
    out["last_exit_code"] = in.nullable_integer("last_exit_code");
    out["last_signal"] = in.nullable_string("last_signal");
    out["last_error"] = in.nullable_string("last_error");
    out["instance_token"] = in.has("instance_token") ? in.nullable_string("instance_token") : Json(nullptr);
    out["last_startup_ms"] = in.has("last_startup_ms") ? in.nullable_integer("last_startup_ms", 0) : Json(nullptr);
    return out;
}

Json completed_payload(const Reader& in) {
    if (!in.value().is_object()) in.fail("", "expected object");
    const std::string kind = in.string("kind");
    if (kind == "control-result") {
        in.require_strict_object({"kind", "value"});
        Json out = Json::object();
        out["kind"] = kind;
        out["value"] = control_result(in.child("value"));
        return out;
    }
    if (kind == "emergency-result") {
        in.require_strict_object({"kind", "value"});
        Json out = Json::object();
        out["kind"] = kind;
        out["value"] = emergency_result(in.child("value"));
        return out;
    }
    if (kind == "service-status") return service_status(in);
    if (kind == "excubitor-status") return excubitor_status(in);
    in.fail("kind", "invalid discriminator value '" + kind + "'");
}

Json accepted_payload(const Reader& in) {
    in.require_strict_object({"kind", "deferred", "target_key"});
    in.literal("kind", Json("accepted"));
    in.literal("deferred", Json(true));
    Json out = Json::object();
    out["kind"] = "accepted";
    out["deferred"] = true;
    out["target_key"] = in.string("target_key");
    return out;
}

Json error_body(const Reader& in) {
    in.require_strict_object({"code", "message"});
    Json out = Json::object();
    out["code"] = in.string("code", 1, 128);
    out["message"] = in.string("message", 1, kErrorJsonBytes);
    return out;
}

} // namespace

Json canonical_response(const Json& response) {
    const Reader in(response, "");
    if (!response.is_object()) in.fail("", "expected object");
    const std::string state = in.string("state");
    in.require_strict_object({"protocol_version", "operation_id", "ok", "state", "payload", "error"});
    Json out = Json::object();
    in.literal("protocol_version", Json(kProtocolVersion));
    out["protocol_version"] = kProtocolVersion;
    out["operation_id"] = in.string("operation_id", 1);
    if (state == "accepted") {
        in.literal("ok", Json(true));
        out["ok"] = true;
        out["state"] = state;
        out["payload"] = accepted_payload(in.child("payload"));
        in.absent("error");
    } else if (state == "completed") {
        in.literal("ok", Json(true));
        out["ok"] = true;
        out["state"] = state;
        if (in.has("payload")) out["payload"] = completed_payload(in.child("payload"));
        in.absent("error");
    } else if (state == "failed") {
        in.literal("ok", Json(false));
        out["ok"] = false;
        out["state"] = state;
        if (in.has("payload")) out["payload"] = completed_payload(in.child("payload"));
        out["error"] = error_body(in.child("error"));
    } else {
        in.fail("state", "invalid discriminator value '" + state + "'");
    }
    return out;
}

} // namespace excubitor::local_control
