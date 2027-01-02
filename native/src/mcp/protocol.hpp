// Domain: mcp-server
// The Model Context Protocol server as the MCP SDK answers for Node: JSON-RPC 2.0 with initialize, ping, tools/list and
// tools/call. It keeps nothing between messages.
#pragma once

#include <lapilli/json.hpp>

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace excubitor::mcp {

using lapilli::Json;

/** What a server offers: its name and its tools. Asked by several threads at once. */
class ToolHost {
public:
    virtual ~ToolHost() = default;
    /** serverInfo: {name, version} */
    [[nodiscard]] virtual Json info() const = 0;
    /** tools/list's array. */
    [[nodiscard]] virtual Json list() const = 0;
    /**
     * tools/call's result: {content: [{type, text}], isError?}. `arguments` is nullptr when the call has none. An unknown tool or bad
     * arguments are an error result too. Setting `cancel` ends what the call waits for.
     */
    [[nodiscard]] virtual Json call(const std::string& name, const Json* arguments, const std::atomic<bool>* cancel) const = 0;
};

/** {content: [{type: "text", text}]}, isError when it is one. */
Json text_result(const std::string& text, bool error = false);
/** The refusals the SDK writes: "MCP error -32602: Tool x not found" and the like. */
Json no_such_tool(const std::string& name);
Json bad_arguments(const std::string& name, const std::string& problems);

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
Json answer_request(const ToolHost& tools, const Json& request, const std::atomic<bool>* cancel = nullptr);

/**
 * The stdio server: one message a line. `read_line` gives the next line, nullopt at the end; `write` takes one line with its
 * "\n". Requests run side by side; returns once every one is answered after the end.
 */
void serve_lines(const ToolHost& tools, const std::function<std::optional<std::string>()>& read_line, const std::function<void(const std::string&)>& write);

} // namespace excubitor::mcp
