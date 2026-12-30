// Domain: local-control
// Responses the supervisor writes (protocol.ts failedResponse, supervisor.ts acceptedResponse /
// completedResponse), with the keys in the order Node builds them.
#pragma once

#include "lapilli/json.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace excubitor::supervisor {

using lapilli::Json;

inline constexpr std::size_t kOutputJsonBytes = 24 * 1024;
inline constexpr std::size_t kCommandJsonBytes = 4 * 1024;
inline constexpr std::size_t kErrorJsonBytes = 4 * 1024;

struct Truncated {
    std::string value;
    bool truncated = false;
};

/**
 * protocol.ts truncateJsonString: the longest UTF-16 prefix whose JSON.stringify fits in
 * `max_encoded_bytes` UTF-8 bytes, never ending in half of a surrogate pair.
 */
Truncated truncate_json_string(std::string_view value, std::size_t max_encoded_bytes);

Json failed_response(const std::string& operation_id, const std::string& code, const std::string& message,
                     const std::optional<Json>& payload = std::nullopt);
Json completed_response(const std::string& operation_id, const Json& payload);
/** One line of a version 2 operation under way: the units that changed. */
Json units_line(const std::string& operation_id, const Json& units);
Json accepted_response(const std::string& operation_id, const std::string& target_key);

} // namespace excubitor::supervisor
