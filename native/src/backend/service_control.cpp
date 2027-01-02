// Domain: http-api
#include "backend/service_control.hpp"
#include "local_control/protocol.hpp"
#include <set>

namespace excubitor::backend {
namespace {

std::optional<ControlDiagnostic> guard_error(ControlGuard guard) {
    switch (guard) {
        case ControlGuard::allowed: return std::nullopt;
        case ControlGuard::invalid_host: return ControlDiagnostic{403, "invalid_host"};
        case ControlGuard::invalid_origin: return ControlDiagnostic{403, "invalid_origin"};
        case ControlGuard::cross_site_request: return ControlDiagnostic{403, "cross_site_request"};
        case ControlGuard::access_required: return ControlDiagnostic{401, "access_required"};
        case ControlGuard::json_required: return ControlDiagnostic{415, "json_required"};
        default: return ControlDiagnostic{403, "denied"};
    }
}

} // namespace

// Reject duplicate (including escaped) keys rather than trusting a lossy DOM.
std::optional<Json> strict_control_json(std::string_view raw) {
    if (raw.find('\0')!=std::string_view::npos) return std::nullopt;
    bool valid=true;
    std::vector<std::set<std::string>> keys;
    auto check=[&](int depth, Json::parse_event_t event, Json& value) {
        using E=Json::parse_event_t;
        if (depth>12) throw std::invalid_argument("invalid nesting");
        if (event==E::object_start) keys.emplace_back();
        if (event==E::key && !keys.back().insert(value.get<std::string>()).second) valid=false;
        if (event==E::object_end) keys.pop_back();
        return true;
    };
    try {
        auto parsed=Json::parse(raw.begin(),raw.end(),check,false);
        if (valid && !parsed.is_discarded()) return parsed;
    } catch (const std::invalid_argument&) {}
    return std::nullopt;
}

ControlPlan plan_service_control(const ControlInput& input, const Json& catalog) {
    if (const auto error = guard_error(input.guard)) return *error;
    const auto services = catalog.find("services");
    if (services == catalog.end() || !services->is_array()) return ControlDiagnostic{404, "not_found"};
    const Json* target = nullptr;
    for (const auto& service : *services) {
        if (!service.is_object() || !service.contains("code") || service.at("code") != input.code) continue;
        if (target) return ControlDiagnostic{400, "ambiguous_target"};
        target = &service;
    }
    if (!target) return ControlDiagnostic{404, "not_found"};

    const auto body = lapilli::json::try_parse(input.body);
    if (!body || !body->is_object() || !body->contains("action") || !body->at("action").is_string())
        return ControlDiagnostic{400, "invalid_body"};
    const auto& action = body->at("action").get_ref<const std::string&>();
    if (action != "start" && action != "stop" && action != "restart") return ControlDiagnostic{400, "invalid_body"};
    if (action != "stop" && target->contains("disabled") && target->at("disabled") != false)
        return ControlDiagnostic{400, "service_disabled"};

    // Only this route's three actions. No caller-selected target kind, dispatch, parameters,
    // operation id or actor from the body. The supervisor rechecks its own current catalog.
    local_control::RequestInput request;
    request.target = local_control::Target::service(input.code);
    request.action = action;
    request.actor = input.actor_header.value_or("anonymous");
    request.operation_id = input.operation_id;
    try {
        return local_control::build_request(request);
    } catch (const local_control::RequestValidationError&) {
        return ControlDiagnostic{502, "local_control_invalid_response"};
    }
}

ControlDiagnostic diagnose_service_control(const std::string& operation_id, const std::optional<Json>& reply) {
    if (!reply) return {503, "local_control_unavailable"};
    const ControlDiagnostic invalid{502, "local_control_invalid_response"};
    try {
        const auto response = local_control::canonical_response(*reply);
        if (response.at("operation_id") != operation_id) return invalid;
        if (response.at("state") == "accepted") return {502, "pending"};
        if (response.contains("error")) {
            const auto& code = response.at("error").at("code");
            if (code == "OPERATION_ID_CONFLICT") return {502, "operation_id_conflict"};
            if (code == "INTERRUPTED") return {502, "interrupted"};
            if (code == "SUPERVISOR_START_FAILED") return {502, "supervisor_start_failed"};
            if (code == "SERVICE_DISABLED") return {502, "service_disabled"};
            if (code == "SERVICE_NOT_FOUND") return {502, "service_not_found"};
            if (code == "SUPERVISOR_CLOSING") return {502, "supervisor_closing"};
            if (code == "OPERATION_FAILED") return {502, "operation_failed"};
        }
        if (!response.contains("payload") || response.at("payload").at("kind") != "control-result") return invalid;
        const auto& value = response.at("payload").at("value");
        if (value.at("ok") != response.at("ok")) return invalid;
        if (value.at("ok") == true) return {200, "completed"};
        return {502, "control_failed"};
    } catch (const local_control::ResponseValidationError&) {
        return invalid;
    } catch (const Json::exception&) {
        return invalid;
    }
}

} // namespace excubitor::backend
