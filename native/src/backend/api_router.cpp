// Domain: http-api
#include "backend/api_router.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cmath>
#include <exception>

namespace excubitor::backend {

using lapilli::Json;

namespace {

std::string cut(const std::string& value, std::size_t max) {
    return lapilli::text::js_length(value) > max ? lapilli::text::js_slice(value, 0, static_cast<long long>(max)) + "..." : value;
}

bool secret_name(const std::string& name) {
    const std::string key = lapilli::text::ascii_lower(name);
    for (const char* word : {"token", "secret", "password", "key", "auth"}) {
        if (key.find(word) != std::string::npos) return true;
    }
    return false;
}

Json or_null(const std::optional<std::string>& value) { return value ? Json(*value) : Json(nullptr); }

LocalResponse error_response(int status, const char* error) { return json_response(Json{{"error", error}}, status); }

bool is_guarded(const std::string& path) { return path == "/api" || path.rfind("/api/", 0) == 0 || path == "/mcp"; }

} // namespace

std::string ApiRequest::param(const std::string& name) const {
    const auto found = params.find(name);
    return found == params.end() ? std::string() : found->second;
}

std::optional<std::string> ApiRequest::query_value(std::string_view name) const { return lapilli::url::query_get(query, name); }

Json ApiRequest::json_or_empty() const {
    auto value = lapilli::json::try_parse(http.body);
    return value ? std::move(*value) : Json::object();
}

Json ApiRequest::json_or_null() const { return lapilli::json::try_parse(http.body).value_or(Json(nullptr)); }

double ApiRequest::window_minutes() const {
    const auto given = query_value("window_min");
    const double value = given ? lapilli::js_math::js_to_number(*given) : 120;
    return std::clamp(std::isfinite(value) ? value : 120, 1.0, 1440.0);
}

std::string ApiRequest::actor(const std::string& fallback) const { return http.header("x-excubitor-actor").value_or(fallback); }

LocalResponse json_response(const Json& value, int status) {
    LocalResponse response;
    response.status = status;
    response.content_type = "application/json";
    response.body = lapilli::json::stringify(value);
    return response;
}

std::optional<std::map<std::string, std::string>> match_path(const std::vector<std::string>& segments, std::string_view path) {
    if (path.empty() || path.front() != '/') return std::nullopt;
    const std::vector<std::string> parts = lapilli::text::split(path.substr(1), '/');
    std::map<std::string, std::string> params;
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const std::string& segment = segments[i];
        if (segment == "*" && i + 1 == segments.size()) return params;
        if (i >= parts.size()) return std::nullopt;
        if (segment.size() > 1 && segment.front() == ':') {
            if (parts[i].empty()) return std::nullopt;
            params[segment.substr(1)] = lapilli::url::decode_uri_component(parts[i]).value_or(parts[i]);
        } else if (segment != parts[i]) {
            return std::nullopt;
        }
    }
    if (parts.size() != segments.size()) return std::nullopt;
    return params;
}

bool is_local_request(const HttpRequest& request) {
    const auto url = lapilli::url::parse("http://" + request.header("host").value_or("") + "/");
    if (!url || (url->hostname != "localhost" && url->hostname != "127.0.0.1" && url->hostname != "[::1]")) return false;
    const std::string origin = request.header("origin").value_or("");
    return origin.empty() || origin == url->origin();
}

Json redacted_query(const lapilli::url::QueryList& query) {
    if (query.empty()) return nullptr;
    Json out = Json::object();
    for (const auto& [name, value] : query) out[name] = secret_name(name) ? "[redacted]" : cut(value, 200);
    return out;
}

ApiRouter::ApiRouter(ApiRouterOptions options) : options_(std::move(options)) {}

void ApiRouter::add(const std::string& method, const std::string& pattern, ApiHandler handler) {
    routes_.push_back({method, lapilli::text::split(std::string_view(pattern).substr(1), '/'), std::move(handler)});
}

const ApiRouter::Route* ApiRouter::find(const std::string& method, const std::string& path,
                                        std::map<std::string, std::string>& params) const {
    for (const auto& candidate : routes_) {
        if (candidate.method != "ALL" && candidate.method != method && !(candidate.method == "GET" && method == "HEAD")) continue;
        if (auto matched = match_path(candidate.segments, path)) {
            params = std::move(*matched);
            return &candidate;
        }
    }
    return nullptr;
}

bool ApiRouter::takes(const std::string& method, const std::string& path) const {
    std::map<std::string, std::string> params;
    return find(method, path, params) != nullptr;
}

std::optional<LocalResponse> ApiRouter::guard(const HttpRequest& request) const {
    if (!is_guarded(request.path)) return std::nullopt;
    const auto decision = security::evaluate_browser_request(
        {request.header("host").value_or(""), "http:", request.header("origin"), request.header("sec-fetch-site")}, options_.allowlist);
    if (decision.error) return error_response(403, decision.error->c_str());
    if (decision.requires_access) {
        const auto token = request.header("cf-access-jwt-assertion");
        if (!options_.verify_access || !token || token->empty() || !options_.verify_access(*token)) {
            return error_response(401, "access_required");
        }
    }
    if (request.method != "GET" && request.method != "HEAD" && request.method != "OPTIONS") {
        const std::string type = request.header("content-type").value_or("");
        if (lapilli::text::ascii_lower(lapilli::text::js_trim(type.substr(0, type.find(';')))) != "application/json") {
            return error_response(415, "json_required");
        }
    }
    return std::nullopt;
}

std::optional<LocalResponse> ApiRouter::handle(const HttpRequest& request) const {
    std::map<std::string, std::string> params;
    const Route* route = find(request.method, request.path, params);
    if (route == nullptr) return std::nullopt;
    // Node's guard runs before its request logging: a refused request leaves no log line.
    if (auto refused = guard(request)) return refused;

    auto request_id = request.header("x-request-id");
    if (!request_id) request_id = request.header("x-correlation-id");
    if (!request_id) request_id = options_.new_id();
    auto forwarded = request.header("cf-connecting-ip");
    if (!forwarded) forwarded = request.header("x-forwarded-for");
    const bool streaming =
        lapilli::text::ascii_lower(request.header("accept").value_or("")).find("text/event-stream") != std::string::npos;
    const auto query = lapilli::url::parse_query(request.query);
    Json fields = Json::object();
    fields["request_id"] = *request_id;
    fields["method"] = request.method;
    fields["path"] = request.path;
    fields["query"] = redacted_query(query);
    fields["user_agent"] = or_null(request.header("user-agent"));
    fields["cf_ray"] = or_null(request.header("cf-ray"));
    fields["forwarded_for"] = or_null(forwarded);
    fields["streaming"] = streaming;
    options_.log(30, "request start", fields);

    const long long started = options_.now_ms();
    LocalResponse response;
    std::optional<std::string> failure;
    try {
        response = route->handler(ApiRequest{request, std::move(params), query});
    } catch (const std::exception& error) {
        failure = error.what();
        response = json_response(Json{{"error", "internal_server_error"}, {"message", error.what()}}, 500);
    }
    const long long duration = options_.now_ms() - started;
    fields["status"] = response.status;
    fields["duration_ms"] = duration;
    fields["error"] = or_null(failure);
    if (failure) options_.log(50, "request failed", fields);
    else if (!streaming && duration >= options_.slow_ms) options_.log(40, "request complete slow", fields);
    else if (response.status >= 500) options_.log(40, "request complete error status", fields);
    else options_.log(30, "request complete", fields);
    response.headers.emplace_back("x-excubitor-request-id", *request_id);
    return response;
}

} // namespace excubitor::backend
