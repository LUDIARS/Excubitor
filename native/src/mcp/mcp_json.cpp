// Domain: mcp-server
#include "mcp/mcp_json.hpp"

#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <filesystem>
#include <system_error>
#include <utility>

namespace excubitor::mcp {

using lapilli::Json;

McpJsonResult reconcile_mcp_json(const std::string& root, std::uint16_t port) {
    McpJsonResult out;
    out.path = node_path::join(root, ".mcp.json");
    auto file = lapilli::fs::from_utf8(out.path);
    std::error_code no_link;
    // Written where a link points to, as Node does.
    if (const auto target = std::filesystem::canonical(file, no_link); !no_link) file = target;
    Json current = Json::object();
    if (std::filesystem::exists(file)) {
        auto parsed = lapilli::json::try_parse(lapilli::fs::read_file_or_throw(file, 16u << 20), {}, &out.error);
        if (!parsed || !parsed->is_object()) {
            if (parsed) out.error = "the file holds no JSON object";
            out.reason = "parse_error";
            return out;
        }
        current = std::move(*parsed);
    }
    Json entry = Json::object();
    entry["type"] = "http";
    entry["url"] = "http://127.0.0.1:" + std::to_string(port) + "/mcp";
    Json& servers = current["mcpServers"];
    if (!servers.is_object()) servers = Json::object();
    if (servers.contains("excubitor") && lapilli::json::stringify(servers["excubitor"]) == lapilli::json::stringify(entry)) {
        out.reason = "up_to_date";
        return out;
    }
    servers["excubitor"] = std::move(entry);
    lapilli::fs::write_file_atomic(file, lapilli::json::stringify(current, 2) + "\n");
    out.changed = true;
    out.reason = "updated";
    return out;
}

} // namespace excubitor::mcp
