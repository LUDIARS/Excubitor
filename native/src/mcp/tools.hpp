// Domain: mcp-server
// The MCP tools (src/mcp/tools.ts and the three files beside it): each is a request to this Excubitor's own API, so what
// a tool does and what it may do stays with the routes.
#pragma once

#include "mcp/protocol.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>

#include <atomic>
#include <functional>
#include <string>

namespace excubitor::mcp {

struct ToolOptions {
    /** "http://127.0.0.1:17332" */
    std::string base_url;
    /** The SSH tools (excubitor_terminal_...): not for a client on another machine. */
    bool terminal = true;
    /** The AWS compute tools: not for a client that came through a proxy. */
    bool aws_compute = true;
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
};

class Tools final : public ToolHost {
public:
    explicit Tools(ToolOptions options);

    [[nodiscard]] Json info() const override;
    [[nodiscard]] Json list() const override;
    /** Never throws. Setting `cancel` ends the request to the API. */
    [[nodiscard]] Json call(const std::string& name, const Json* arguments, const std::atomic<bool>* cancel) const override;

private:
    [[nodiscard]] bool offered(const std::string& name) const;

    ToolOptions options_;
};

/** What JSON.parse throws for `text`, which is no JSON. */
std::string json_parse_error(const std::string& text);

} // namespace excubitor::mcp
