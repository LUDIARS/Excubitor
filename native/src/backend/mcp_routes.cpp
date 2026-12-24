// Domain: http-api
#include "backend/mcp_routes.hpp"

#include "backend/terminal_routes.hpp"
#include "mcp/tools.hpp"

#include <lapilli/text.hpp>

#include <atomic>
#include <future>
#include <memory>
#include <utility>
#include <vector>

namespace excubitor::backend {
namespace {

using lapilli::Json;

LocalResponse refused(int status, int code, const std::string& message) { return mcp_error(status, code, message); }

/** Answers the requests one after another, each as one event. */
void answer_all(const mcp::ToolHost& tools, const std::vector<Json>& messages, std::chrono::milliseconds keep_alive, StreamWriter& writer) {
    for (const Json& message : messages) {
        if (mcp::message_kind(message) != mcp::MessageKind::request) continue;
        std::atomic<bool> gone{false};
        auto working = std::async(std::launch::async, [&tools, &message, &gone] { return lapilli::json::stringify(mcp::answer_request(tools, message, &gone)); });
        auto quiet_since = std::chrono::steady_clock::now();
        while (working.wait_for(std::min(keep_alive, std::chrono::milliseconds(500))) != std::future_status::ready) {
            bool here = writer.open();
            if (here && std::chrono::steady_clock::now() - quiet_since >= keep_alive) {
                here = writer.write(": keepalive\n\n");
                quiet_since = std::chrono::steady_clock::now();
            }
            if (!here) gone = true;
        }
        if (!writer.write("event: message\ndata: " + working.get() + "\n\n")) return;
    }
}

} // namespace

LocalResponse mcp_error(int status, int code, const std::string& message, HeaderList headers) {
    Json error = Json::object();
    error["code"] = code;
    error["message"] = message;
    Json body = Json::object();
    body["jsonrpc"] = "2.0";
    body["error"] = std::move(error);
    body["id"] = nullptr;
    LocalResponse response = json_response(body, status);
    response.headers = std::move(headers);
    return response;
}

LocalResponse answer_mcp_post(const LocalRequest& request, const std::function<std::shared_ptr<const mcp::ToolHost>()>& tools_for_request,
                              std::chrono::milliseconds keep_alive) {
    const std::string accept = request.header("accept").value_or("");
    if (accept.find("application/json") == std::string::npos || accept.find("text/event-stream") == std::string::npos) {
        return refused(406, -32000, "Not Acceptable: Client must accept both application/json and text/event-stream");
    }
    if (!is_json_media_type(request.header("content-type").value_or(""))) {
        return refused(415, -32000, "Unsupported Media Type: Content-Type must be application/json");
    }
    const auto body = lapilli::json::try_parse(request.body, {}, nullptr);
    if (!body) return refused(400, -32700, "Parse error: Invalid JSON");
    std::vector<Json> messages;
    if (body->is_array()) {
        for (const Json& message : *body) messages.push_back(message);
    } else {
        messages.push_back(*body);
    }
    bool starts = false;
    bool asks = false;
    for (const Json& message : messages) {
        const mcp::MessageKind kind = mcp::message_kind(message);
        if (kind == mcp::MessageKind::invalid) return refused(400, -32700, "Parse error: Invalid JSON-RPC message");
        asks = asks || kind == mcp::MessageKind::request;
        starts = starts || mcp::is_initialize(message);
    }
    if (starts && messages.size() > 1) return refused(400, -32600, "Invalid Request: Only one initialization request is allowed");
    const auto version = request.header("mcp-protocol-version");
    if (!starts && version && !mcp::speaks_version(*version)) {
        return refused(400, -32000, "Bad Request: Unsupported protocol version: " + *version + " (supported versions: " + mcp::spoken_versions() + ")");
    }
    LocalResponse response;
    if (!asks) {
        response.status = 202;
        response.content_type = "text/plain; charset=UTF-8";
        return response;
    }
    response.content_type = "text/event-stream";
    response.headers = {{"Cache-Control", "no-cache, no-transform"}, {"X-Accel-Buffering", "no"}};
    response.stream = [tools = tools_for_request(), messages = std::move(messages), keep_alive](StreamWriter& writer) {
        answer_all(*tools, messages, keep_alive, writer);
    };
    return response;
}

bool is_json_media_type(const std::string& header) {
    const std::size_t end = header.find(';');
    if (lapilli::text::ascii_lower(lapilli::text::js_trim(header.substr(0, end))) != "application/json") return false;
    // A comma behind the parameters is a second Content-Type; one inside quotes is not.
    bool quoted = false;
    for (std::size_t i = end; i < header.size(); ++i) {
        if (quoted && header[i] == '\\') ++i;
        else if (header[i] == '"') quoted = !quoted;
        else if (header[i] == ',' && !quoted) return false;
    }
    return true;
}

bool is_local_http_request(const LocalRequest& request) {
    for (const char* name : {"forwarded", "x-forwarded-for", "x-forwarded-host", "cf-connecting-ip", "cf-access-jwt-assertion"}) {
        if (request.header(name)) return false;
    }
    std::string address = request.remote_address;
    if (address.starts_with("::ffff:")) address = address.substr(7);
    if (address != "127.0.0.1" && address != "::1") return false;
    security::BrowserRequest browser;
    browser.host = request.header("host").value_or("");
    browser.protocol = request.https ? "https:" : "http:";
    browser.origin = request.header("origin");
    browser.sec_fetch_site = request.header("sec-fetch-site");
    return !security::evaluate_browser_request(browser, security::BrowserAllowlist{}).error;
}

void add_mcp_routes(ApiRouter& router, McpRoutesDeps deps) {
    router.add("POST", "/mcp", [deps = std::move(deps)](const ApiRequest& request) {
        const auto tools = [&deps, &request] {
            mcp::ToolOptions options;
            options.base_url = deps.base_url;
            options.terminal = is_local_terminal_request(request.http);
            options.aws_compute = is_local_http_request(request.http);
            options.fetch = deps.fetch;
            return std::make_shared<const mcp::Tools>(std::move(options));
        };
        return answer_mcp_post(request.http, tools, deps.keep_alive);
    });
    const auto not_allowed = [](const ApiRequest&) { return refused(405, -32000, "Method not allowed (stateless MCP: POST のみ)"); };
    router.add("GET", "/mcp", not_allowed);
    router.add("DELETE", "/mcp", not_allowed);
}

} // namespace excubitor::backend
