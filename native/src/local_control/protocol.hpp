// Domain: local-control
// @spec Local control operations and test plan
// local-control IPC v1 messages (src/local-control/protocol.ts).
//
// The Node client sends `LocalControlRequestSchema.parse(...)` and prints
// `LocalControlResponseSchema.parse(...)`, so its JSON carries zod's shape: keys in schema order,
// defaults filled in (instance_token, last_startup_ms), unknown keys refused. build_request() and
// canonical_response() reproduce that shape; a request zod would refuse raises the same ZodError
// message (JSON.stringify(issues, null, 2)) for the inputs the CLI can produce.
#pragma once

#include "lapilli/json.hpp"

#include <optional>
#include <stdexcept>
#include <string>

namespace excubitor::local_control {

using lapilli::Json;

inline constexpr int kProtocolVersion = 1;
/** request_service_units() (client.hpp). */
inline constexpr int kUnitProtocolVersion = 2;
inline constexpr std::size_t kOutputJsonBytes = 24 * 1024;
inline constexpr std::size_t kCommandJsonBytes = 4 * 1024;
inline constexpr std::size_t kErrorJsonBytes = 4 * 1024;

struct Target {
    enum class Kind { service, excubitor };
    Kind kind = Kind::excubitor;
    std::string code;  // service only

    static Target service(std::string code) { return {Kind::service, std::move(code)}; }
    static Target excubitor() { return {Kind::excubitor, {}}; }
};

struct RequestInput {
    std::string operation_id;
    Target target;
    std::string action;
    std::string actor = "local-tool";
    std::string dispatch = "execute";
    /** parameters.port (the only parameter the CLI passes). */
    std::optional<double> port;
    /** parameters.prompt (claude-port-fix from the Web UI). */
    std::optional<std::string> prompt;
    /** parameters.build = "never" (a service's start / restart): the caller has just built the checkout. */
    bool built = false;
};

/** A request LocalControlRequestSchema refuses; what() is zod's ZodError message. */
class RequestValidationError : public std::runtime_error {
public:
    explicit RequestValidationError(const std::string& message) : std::runtime_error(message) {}
};

/** A response LocalControlResponseSchema refuses. */
class ResponseValidationError : public std::runtime_error {
public:
    explicit ResponseValidationError(const std::string& message) : std::runtime_error(message) {}
};

bool is_known_action(std::string_view action) noexcept;
bool is_emergency_action(std::string_view action) noexcept;

/** The request as zod outputs it. Throws RequestValidationError. */
Json build_request(const RequestInput& input);

/** The response as zod outputs it (schema key order, defaults). Throws ResponseValidationError. */
Json canonical_response(const Json& response);

/** "service:<code>" / "excubitor". */
std::string target_key(const Target& target);

/** The CLI's human-readable line for a canonical response (renderResponse in cli.ts). */
std::string render_response(const Json& response);

} // namespace excubitor::local_control
