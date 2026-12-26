// Domain: mcp-server
// <arsRoot>/.mcp.json (src/mcp/mcp-json.ts): the file Claude Code reads its MCP servers from. The backend keeps its own
// entry there, {"type": "http", "url": "http://127.0.0.1:<port>/mcp"}, and leaves the others alone.
#pragma once

#include <cstdint>
#include <string>

namespace excubitor::mcp {

struct McpJsonResult {
    std::string path;
    bool changed = false;
    /** up_to_date / updated / parse_error */
    std::string reason;
    /** For parse_error. */
    std::string error;
};

/** Writes the entry unless it is there already. A file that is no JSON is left as it is. Throws when it cannot be written. */
McpJsonResult reconcile_mcp_json(const std::string& root, std::uint16_t port);

} // namespace excubitor::mcp
