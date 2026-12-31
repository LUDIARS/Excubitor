// Domain: http-api
// Stage 5c: pure translation for the existing POST /api/v1/services/:code/control route.
// No HTTP registration, IPC transport, service activation or process management here.
#pragma once

#include <lapilli/json.hpp>
#include <optional>
#include <string>
#include <variant>

namespace excubitor::backend {

using lapilli::Json;

// Trusted result from the browser / admin access / media-type middleware, never from JSON.
// Without a verified decision the request cannot reach catalog lookup.
enum class ControlGuard { denied, invalid_host, invalid_origin, cross_site_request, access_required, json_required, allowed };

struct ControlInput {
    ControlGuard guard = ControlGuard::denied;
    std::string code; // decoded route parameter
    std::string body;
    std::optional<std::string> actor_header; // attribution only
    std::string operation_id; // generated internally, retained for an IPC retry
};

struct ControlDiagnostic {
    int status;
    std::string reason; // closed set of labels, no upstream output
};

using ControlPlan = std::variant<ControlDiagnostic, Json>;

std::optional<Json> strict_control_json(std::string_view raw);

// Expects a validated current catalog. A successful plan is an IPC v1 request only.
ControlPlan plan_service_control(const ControlInput& input, const Json& catalog);

// A missing reply denotes transport unavailability. Never imply completion from an acceptance.
ControlDiagnostic diagnose_service_control(const std::string& operation_id, const std::optional<Json>& reply);

} // namespace excubitor::backend
