// Domain: http-api
// POST /mcp (src/mcp/http.ts): the MCP server for every session on this machine, over the Streamable HTTP transport without
// sessions. Each request is a whole exchange, answered as an event stream; GET and DELETE have nothing to answer (405).
#pragma once

#include "backend/api_router.hpp"
#include "mcp/protocol.hpp"

#include <lapilli/http/client.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <string>

namespace excubitor::backend {

struct McpRoutesDeps {
    /** The tools' own API: "http://127.0.0.1:17332". */
    std::string base_url;
    /** Unset: lapilli::http::fetch. */
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
    /** A comment line goes out this often while a tool works, so that nothing on the way gives up. */
    std::chrono::milliseconds keep_alive{15000};
};

/**
 * StreamableHTTPServerTransport without sessions: the answer to one POST. `tools_for_request` is only asked once the message is sound; it
 * must not be null.
 */
LocalResponse answer_mcp_post(const LocalRequest& request, const std::function<std::shared_ptr<const mcp::ToolHost>()>& tools_for_request,
                              std::chrono::milliseconds keep_alive);

/** A JSON-RPC error that belongs to no request. */
LocalResponse mcp_error(int status, int code, const std::string& message, HeaderList headers = {});

void add_mcp_routes(ApiRouter& router, McpRoutesDeps deps);

/** isLocalHttpRequest (src/security/local-http.ts): from this machine, through no proxy, by a page of this machine at most. */
bool is_local_http_request(const LocalRequest& request);

/** A Content-Type whose media type is application/json, whatever its parameters. */
bool is_json_media_type(const std::string& header);

} // namespace excubitor::backend
