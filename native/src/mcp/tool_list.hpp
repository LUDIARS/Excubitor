// Domain: mcp-server
// The tools Excubitor offers to an MCP client (src/mcp/tools.ts, site-tools.ts, terminal-tools.ts, aws-compute-tools.ts).
// This list is what tools/list answers and what the arguments of a call are checked against (mcp/arguments.hpp).
#pragma once

#include <lapilli/json.hpp>

namespace excubitor::mcp {

using lapilli::Json;

/** Every tool in the order Node registers them: {name, description, inputSchema, execution}. */
const Json& tool_definitions();

} // namespace excubitor::mcp
