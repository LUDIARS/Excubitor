// Domain: mcp-server
#include "remote_mcp/http.hpp"

#include <lapilli/text.hpp>

#include <cstdio>
#include <ctime>

#include <utility>
#include <vector>

namespace excubitor::remote_mcp {
namespace {

using lapilli::Json;

Response refused(int status, int code, const std::string& message) { return mcp_error(status, code, message); }

} // namespace

Response json_response(const Json& value, int status) {
    Response out;
    out.status = status;
    out.content_type = "application/json";
    out.body = lapilli::json::stringify(value);
    return out;
}

Response mcp_error(int status, int code, const std::string& message, HeaderList headers) {
    Json error = Json::object();
    error["code"] = code;
    error["message"] = message;
    Json body = Json::object();
    body["jsonrpc"] = "2.0";
    body["error"] = std::move(error);
    body["id"] = nullptr;
    Response response = json_response(body, status);
    response.headers = std::move(headers);
    return response;
}

Response answer_mcp_post(const Request& request, const std::function<std::shared_ptr<const mcp::ToolHost>()>& tools_for_request) {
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
    Response response;
    if (!asks) {
        response.status = 202;
        response.content_type = "text/plain; charset=UTF-8";
        return response;
    }
    const auto tools = tools_for_request();
    response.content_type = "text/event-stream";
    response.headers = {{"Cache-Control", "no-cache, no-transform"}, {"X-Accel-Buffering", "no"}};
    for (const Json& message : messages) {
        if (mcp::message_kind(message) != mcp::MessageKind::request) continue;
        response.body += "event: message\ndata: " + lapilli::json::stringify(mcp::answer_request(*tools, message)) + "\n\n";
    }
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

lapilli::http::ServerResponse to_server_response(const Response& response) {
    lapilli::http::ServerResponse out;
    out.status = response.status;
    out.body = response.body;
    bool cache = false;
    for (const auto& [name, value] : response.headers) {
        if (lapilli::text::ascii_lower(name) == "cache-control") cache = true;
        out.headers.emplace_back(name, value);
    }
    if (!response.content_type.empty()) lapilli::http::set_header(out.headers, "Content-Type", response.content_type);
    if (!cache) out.headers.emplace_back("Cache-Control", "no-store");
    return out;
}

std::string iso_time(long long ms) {
    const std::time_t seconds = static_cast<std::time_t>(ms / 1000);
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts, &seconds);
#else
    gmtime_r(&seconds, &parts);
#endif
    char text[32];
    std::snprintf(text, sizeof text, "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", parts.tm_year + 1900, parts.tm_mon + 1, parts.tm_mday, parts.tm_hour,
                  parts.tm_min, parts.tm_sec, static_cast<int>(ms % 1000));
    return text;
}

} // namespace excubitor::remote_mcp
