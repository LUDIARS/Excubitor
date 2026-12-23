// The Model Context Protocol server as the MCP SDK answers for Node: JSON-RPC 2.0 with initialize, ping, tools/list and
// tools/call. It keeps nothing between messages.
#pragma once

#include "mcp/tools.hpp"

#include <lapilli/json.hpp>

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace excubitor::mcp {

enum class MessageKind { request, notification, response, invalid };

/** What JSONRPCMessageSchema makes of a message. */
MessageKind message_kind(const Json& message);

/** A complete initialize request. */
bool is_initialize(const Json& message);

/** The versions this server speaks, the newest first. */
bool speaks_version(std::string_view version);
/** "2025-11-25, 2025-06-18, ..." */
std::string spoken_versions();

/** The answer to one request (message_kind request). Never throws. */
Json answer_request(const Tools& tools, const Json& request, const std::atomic<bool>* cancel = nullptr);

/**
 * The stdio server: one message a line. `read_line` gives the next line, nullopt at the end; `write` takes one line with its
 * "\n". Requests run side by side; returns once every one is answered after the end.
 */
void serve_lines(const Tools& tools, const std::function<std::optional<std::string>()>& read_line, const std::function<void(const std::string&)>& write);

} // namespace excubitor::mcp
