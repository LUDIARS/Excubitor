// Domain: mcp-server
// Checks a call's arguments against the tool's inputSchema, with the words zod uses (the MCP SDK hands them to the client).
// Knows the parts of JSON Schema the tools use: type (one, or boolean|null), enum, minLength / maxLength, pattern, format uuid and
// date-time, minimum / exclusiveMinimum / maximum, default, items, properties / required, additionalProperties, a local $ref.
#pragma once

#include <lapilli/json.hpp>

#include <string>
#include <vector>

namespace excubitor::mcp {

using lapilli::Json;

struct CheckedArguments {
    /** The known arguments in the schema's order, defaults filled in. Only meaningful without problems. */
    Json values = Json::object();
    /** "Required at code", "Expected string, received number at codes[1]", ... */
    std::vector<std::string> problems;

    /** All problems as the SDK joins them. */
    [[nodiscard]] std::string message() const;
};

/** `given` is nullptr when the call has no arguments. */
CheckedArguments check_arguments(const Json& schema, const Json* given);

/** z.string().datetime({ offset: true }) */
bool is_offset_datetime(const std::string& text);
/** z.string().uuid() */
bool is_uuid(const std::string& text);

} // namespace excubitor::mcp
