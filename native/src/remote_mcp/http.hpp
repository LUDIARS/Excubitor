// Domain: mcp-server
// The HTTP side of the remote MCP server, on lapilli::http::Server (its own loopback listener, apart from the backend's
// 17332 relay). POST /mcp is the Streamable HTTP transport without sessions (src/mcp/http.ts): each request is a whole
// exchange, answered as one event stream; GET and DELETE have nothing to answer (405).
//
// Unlike the stage-6b relay this answer is not streamed: the events go out together once every request is answered, so no
// keep-alive comment is sent while a tool waits. A front that cuts idle connections must allow the longest tool call.
#pragma once

#include "mcp/protocol.hpp"

#include <lapilli/http/common.hpp>
#include <lapilli/http/server.hpp>
#include <lapilli/json.hpp>

#include <functional>
#include <memory>
#include <string>

namespace excubitor::remote_mcp {

using Request = lapilli::http::ServerRequest;
using HeaderList = lapilli::http::Headers;

struct Response {
    int status = 200;
    std::string content_type = "application/json";
    std::string body;
    /** Extra response headers. `Cache-Control: no-store` is sent unless one of them replaces it. */
    HeaderList headers;
};

/** c.json(value, status). */
Response json_response(const lapilli::Json& value, int status = 200);

/** A JSON-RPC error that belongs to no request. */
Response mcp_error(int status, int code, const std::string& message, HeaderList headers = {});

/** StreamableHTTPServerTransport without sessions: the answer to one POST. `tools_for_request` is only asked once the message is sound. */
Response answer_mcp_post(const Request& request, const std::function<std::shared_ptr<const mcp::ToolHost>()>& tools_for_request);

/** A Content-Type whose media type is application/json, whatever its parameters. */
bool is_json_media_type(const std::string& header);

/** new Date(ms).toISOString() */
std::string iso_time(long long ms);

/** The response as the server sends it. */
lapilli::http::ServerResponse to_server_response(const Response& response);

} // namespace excubitor::remote_mcp
