// The MCP tools (src/mcp/tools.ts and the three files beside it): each is a request to this Excubitor's own API, so what
// a tool does and what it may do stays with the routes.
#pragma once

#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>

#include <atomic>
#include <functional>
#include <string>

namespace excubitor::mcp {

using lapilli::Json;

struct ToolOptions {
    /** "http://127.0.0.1:17332" */
    std::string base_url;
    /** The SSH tools (excubitor_terminal_...): not for a client on another machine. */
    bool terminal = true;
    /** The AWS compute tools: not for a client that came through a proxy. */
    bool aws_compute = true;
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
};

class Tools {
public:
    explicit Tools(ToolOptions options);

    /** tools/list's array. */
    [[nodiscard]] Json list() const;

    /**
     * tools/call's result: {content: [{type, text}], isError?}. `arguments` is nullptr when the call has none. Never throws; an
     * unknown tool or bad arguments are an error result too. Setting `cancel` ends the request to the API.
     */
    [[nodiscard]] Json call(const std::string& name, const Json* arguments, const std::atomic<bool>* cancel = nullptr) const;

private:
    [[nodiscard]] bool offered(const std::string& name) const;

    ToolOptions options_;
};

/** What JSON.parse throws for `text`, which is no JSON. */
std::string json_parse_error(const std::string& text);

} // namespace excubitor::mcp
