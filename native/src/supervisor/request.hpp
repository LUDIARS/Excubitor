// Domain: local-control
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
// The supervisor's side of local-control IPC v1 (src/local-control/protocol.ts and server.ts):
// a received request is checked like LocalControlRequestSchema.safeParse, and a refusal carries
// zod's first issue message, so the Node and C++ supervisors answer bad requests with the same
// INVALID_REQUEST text.
#pragma once

#include "lapilli/json.hpp"

#include <optional>
#include <string>
#include <variant>

namespace excubitor::supervisor {

using lapilli::Json;

inline constexpr int kProtocolVersion = 1;
/** A service's start, stop or restart, answered line by line with its units (unit_operations.hpp). */
inline constexpr int kUnitProtocolVersion = 2;

/** A request that passed LocalControlRequestSchema (dispatch defaults to "execute"). */
struct Request {
    int version = kProtocolVersion;
    std::string operation_id;
    /** "service" or "excubitor". */
    std::string target_kind;
    /** The service code; empty for the excubitor target. */
    std::string code;
    std::string action;
    std::string actor;
    std::string dispatch = "execute";
    /** parameters as received (port and prompt: kill-port / claude-port-fix; build: a service's start / restart), or null. */
    Json parameters;
    Json runtime = nullptr; // Transient. Never include in UnitRecord or diagnostics.
    long long peer_pid = 0; // Transport metadata only. Never parsed from the wire.

    /** parameters.build is "never": the caller has just built this checkout. */
    [[nodiscard]] bool built() const;
    /** kill-port or claude-port-fix. */
    [[nodiscard]] bool is_emergency() const { return action == "kill-port" || action == "claude-port-fix"; }
    [[nodiscard]] bool is_service() const { return target_kind == "service"; }
    /** targetKey(): "service:<code>" or "excubitor". */
    [[nodiscard]] std::string target_key() const;
};

/** The request, or zod's first issue message. */
std::variant<Request, std::string> parse_request(const Json& value);

/** server.ts readOperationId: a non-empty string operation_id, else "invalid". */
std::string read_operation_id(const Json& value);

} // namespace excubitor::supervisor
