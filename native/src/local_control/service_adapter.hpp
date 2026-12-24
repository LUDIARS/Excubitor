// Domain: local-control
// The backend's side of the supervisor (src/local-control/service-adapter.ts): one operation asked over
// the local-control pipe, a refusal or a missing supervisor turned into the same result shape.
#pragma once

#include "local_control/client.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::local_control {

/** request_local_control, or a test's stand-in. */
using Requester = std::function<Json(const RequestInput&, const ClientOptions&)>;

class ServiceAdapter {
public:
    explicit ServiceAdapter(Requester request = {});

    /** controlServiceViaLocalTool: a LocalControlResult, with `local_control_error` when there was no answer.
        `built`: the caller has just run build_command here; start and restart do not run it again. */
    [[nodiscard]] Json control(const std::string& code, const std::string& action, const std::string& actor, bool built = false) const;
    /** emergencyServiceViaLocalTool: a LocalEmergencyResult, likewise. */
    [[nodiscard]] Json emergency(const std::string& code, const std::string& action, const std::string& actor,
                                 const std::optional<double>& port, const std::optional<std::string>& prompt) const;
    /** localControlStatus: the excubitor-status payload. Throws. */
    [[nodiscard]] Json excubitor_status(const ClientOptions& options = {}) const;
    [[nodiscard]] Json request(const RequestInput& input, const ClientOptions& options = {}) const { return request_(input, options); }

private:
    Requester request_;
};

/** isUnavailable: the supervisor is not there (as opposed to an answer that makes no sense). */
bool is_unavailable(const std::string& message);

/** The payload when it has this kind. */
std::optional<Json> payload_of(const Json& response, const char* kind);
/** response.error?.message */
std::optional<std::string> error_message_of(const Json& response);

} // namespace excubitor::local_control
