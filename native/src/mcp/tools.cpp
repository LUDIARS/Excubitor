// Domain: mcp-server
#include "mcp/tools.hpp"

#include "mcp/arguments.hpp"
#include "mcp/tool_list.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <chrono>
#include <initializer_list>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace excubitor::mcp {
namespace {

using lapilli::http::ClientRequest;
using lapilli::http::ClientResponse;
using lapilli::url::encode_uri_component;
using std::chrono::milliseconds;

constexpr std::size_t kMostAnswer = 64u << 20;

/** response.json(). Throws with JSON.parse's words. */
Json body_json(const ClientResponse& response) {
    lapilli::json::JsonLimits limits;
    limits.max_bytes = kMostAnswer;
    limits.max_elements = 8u << 20;
    auto parsed = lapilli::json::try_parse(response.body, limits, nullptr);
    if (!parsed) throw std::runtime_error(json_parse_error(response.body));
    return std::move(*parsed);
}

/** The request did not reach the backend, so nothing can have come of it (cancelled: nobody is left to read this). */
bool never_sent(lapilli::http::FetchErrorKind kind) {
    using enum lapilli::http::FetchErrorKind;
    return kind != timeout && kind != too_large && kind != header_too_large && kind != protocol;
}

/** One call: its checked arguments and the way to the API. */
class Call {
public:
    Call(const ToolOptions& options, const std::string& name, Json arguments, const std::atomic<bool>* cancel)
        : options_(options), name_(name), arguments_(std::move(arguments)), cancel_(cancel) {}

    Json run() {
        const std::string tool = name_.substr(std::string("excubitor_").size());
        if (tool == "site_coverage") return site_coverage();
        if (tool == "terminal_connections") return terminal("/profiles", nullptr);
        if (tool == "terminal_exec") {
            Json body = Json::object();
            body["command"] = arguments_["command"];
            body["timeoutMs"] = arguments_["timeoutMs"];
            return terminal("/profiles/" + word("id") + "/exec", &body);
        }
        if (tool.starts_with("aws_compute_")) return aws_compute(tool);
        try {
            const Json answer = answer_of(tool);
            return text_result(lapilli::json::stringify(answer, 2), refused_);
        } catch (const std::exception& error) {
            return text_result(std::string("error: ") + error.what(), true);
        }
    }

private:
    const ToolOptions& options_;
    const std::string& name_;
    Json arguments_;
    const std::atomic<bool>* cancel_;
    /** A change was answered with something other than 2xx. */
    bool refused_ = false;

    /** The argument as text; "" when it is not given. */
    [[nodiscard]] std::string word(const char* key) const { return arguments_.contains(key) ? arguments_[key].get<std::string>() : std::string(); }
    [[nodiscard]] bool flag(const char* key) const { return arguments_.contains(key) && arguments_[key].get<bool>(); }
    [[nodiscard]] std::string part(const char* key) const { return encode_uri_component(word(key)); }

    /** What JavaScript's JSON.stringify leaves of {key: arguments.key, ...}: the ones that are given. */
    [[nodiscard]] Json given(std::initializer_list<const char*> keys) const {
        Json out = Json::object();
        for (const char* key : keys) {
            if (arguments_.contains(key)) out[key] = arguments_[key];
        }
        return out;
    }

    ClientRequest request(const std::string& method, const std::string& path, const Json* body, lapilli::http::Headers headers, milliseconds timeout) const {
        ClientRequest out;
        out.method = method;
        out.url = options_.base_url + path;
        out.headers = std::move(headers);
        if (body != nullptr) out.body = lapilli::json::stringify(*body);
        out.timeout = timeout;
        out.max_body = kMostAnswer;
        out.cancel = cancel_;
        return out;
    }

    /** fetch without a deadline of its own: Node gives up after five minutes without an answer. */
    ClientResponse api(const std::string& method, const std::string& path, const Json* body) const {
        lapilli::http::Headers headers;
        if (body != nullptr) headers = {{"content-type", "application/json"}, {"x-excubitor-actor", "mcp"}};
        try {
            return options_.fetch(request(method, path, body, std::move(headers), std::chrono::minutes(5)));
        } catch (const lapilli::http::FetchError& error) {
            if (never_sent(error.kind())) throw std::runtime_error("Excubitor backend (" + options_.base_url + ") に接続できません: fetch failed");
            if (body == nullptr) throw std::runtime_error("GET " + path + " → 時間内に答えがありません (接続はできています)");
            throw std::runtime_error("POST " + path + " → 答えを受け取れませんでした。結果は不明で、操作は続いている可能性があります。出し直す前に状態を確かめてください");
        }
    }

    Json get(const std::string& path) const {
        const ClientResponse response = api("GET", path, nullptr);
        if (!response.ok()) throw std::runtime_error("GET " + path + " → " + std::to_string(response.status));
        return body_json(response);
    }

    /** The answer's body whatever the status: the client is shown why an operation was refused, and that it was. */
    Json post(const std::string& path, const Json& body) {
        const ClientResponse response = api("POST", path, &body);
        refused_ = !response.ok();
        auto parsed = lapilli::json::try_parse(response.body, {}, nullptr);
        if (parsed) return std::move(*parsed);
        Json plain = Json::object();
        plain["status"] = response.status;
        plain["body"] = response.body;
        return plain;
    }

    /** codes= and limit= as URLSearchParams writes them, behind `query`. */
    [[nodiscard]] std::string with_query(const std::string& path, lapilli::url::QueryList query, std::initializer_list<const char*> between = {}) const {
        if (arguments_.contains("codes") && !arguments_["codes"].empty()) {
            std::string codes;
            bool first = true;
            for (const Json& code : arguments_["codes"]) {
                codes += (first ? "" : ",") + code.get<std::string>();
                first = false;
            }
            query.emplace_back("codes", codes);
        }
        for (const char* key : between) {
            if (!word(key).empty()) query.emplace_back(key, word(key));
        }
        if (arguments_.contains("limit")) query.emplace_back("limit", lapilli::json::stringify(arguments_["limit"]));
        return query.empty() ? path : path + "?" + lapilli::url::serialize_query(query);
    }

    Json answer_of(const std::string& tool) {
        static const std::map<std::string, std::string> plain = {
            {"list_services", "/api/v1/services"},
            {"ports", "/api/v1/ports"},
            {"memory_summary", "/api/v1/memory/summary"},
            {"federation_services", "/api/v1/federation/services"},
            {"federation_mesh", "/api/v1/federation/mesh"},
            {"list_peers", "/api/v1/peers"},
        };
        if (const auto found = plain.find(tool); found != plain.end()) return get(found->second);
        const std::string service = "/api/v1/services/" + part("code");
        if (tool == "service_detail") return get(service);
        if (tool == "recent_logs") {
            if (word("code").empty()) return get(with_query("/api/v1/logs/recent", {}));
            const std::string limit = arguments_.contains("limit") ? "?limit=" + lapilli::json::stringify(arguments_["limit"]) : "";
            return get(service + "/logs/recent" + limit);
        }
        if (tool == "query_logs") return get(with_query("/api/v1/logs/query", {{"from", word("from")}, {"to", word("to")}}, {"level", "contains"}));
        if (tool == "llm_logs") return get(with_query("/api/v1/logs/llm", {}));
        if (tool == "error_tasks") return get("/api/v1/error-tasks" + (word("state").empty() ? "" : "?state=" + part("state")));
        if (tool == "control_service") return post(service + "/control", given({"action"}));
        if (tool == "update_service") return post(service + "/update", given({"install", "restart"}));
        if (tool == "check_updates") return get(std::string("/api/v1/updates") + (flag("fetch") ? "?fetch=1" : ""));
        if (tool == "branch_status") return get(service + "/branches");
        if (tool == "request_operation") {
            Json body = Json::object();
            body["target"] = Json::object();
            const bool own = word("target") == "excubitor";
            body["target"]["kind"] = own ? "excubitor" : "service";
            if (!own) body["target"]["code"] = word("target");
            body["action"] = word("action");
            return post(peer_path() + "/operations", body);
        }
        if (tool == "operation_status") return get(peer_path() + "/operations/" + part("operation_id"));
        if (tool == "cf_tunnel_routes") return tunnel_routes();
        throw std::runtime_error("no such tool");
    }

    [[nodiscard]] std::string peer_path() const { return word("peer_id").empty() ? "/api/v1" : "/api/v1/peers/" + part("peer_id"); }

    Json tunnel_routes() {
        const std::string routes = "/api/v1/cf-tunnel/routes";
        const std::string action = word("action");
        if (action == "list") return get(routes + (word("tunnel").empty() ? "" : "?tunnel=" + part("tunnel")));
        if (word("hostname").empty()) throw std::runtime_error("action=" + action + " には hostname が必須");
        if (action == "add") {
            if (word("service").empty()) throw std::runtime_error("action=add には service が必須");
            return post(routes, given({"tunnel", "hostname", "service", "path"}));
        }
        // The route, then DNS, then Access. A refusal ends it: a route that is still there must not lose its protection.
        struct Step {
            const char* name;
            std::string path;
            Json body;
        };
        std::vector<Step> steps{{"route", routes + "/remove", given({"tunnel", "hostname", "path"})}};
        if (flag("remove_dns")) steps.push_back({"dns", "/api/v1/cf-tunnel/dns/remove", given({"tunnel", "hostname"})});
        if (flag("remove_access")) {
            steps.push_back({"access", "/api/v1/cf-access/apps/remove", given({"hostname"})});
            if (arguments_.contains("access_service")) steps.back().body["service"] = arguments_["access_service"];
        }
        Json out = Json::object();
        Json skipped = Json::array();
        for (const Step& step : steps) {
            if (refused_) skipped.push_back(step.name);
            else out[step.name] = post(step.path, step.body);
        }
        if (!skipped.empty()) out["skipped"] = std::move(skipped);
        return out;
    }

    Json site_coverage() const {
        try {
            const bool set = word("action") == "set";
            if (set && (word("code").empty() || !arguments_.contains("covered"))) {
                throw std::runtime_error("set requires code and covered (true / false / null)");
            }
            const Json body = given({"covered"});
            const std::string path = std::string("/api/v1/federation/coverage") + (set ? "/" + part("code") : "");
            const ClientResponse response = options_.fetch(request(set ? "PUT" : "GET", path, set ? &body : nullptr,
                                                                   {{"content-type", "application/json"}, {"x-excubitor-actor", "mcp"}}, std::chrono::seconds(10)));
            Json out = Json::object();
            out["status"] = response.status;
            out["data"] = body_json(response);
            return text_result(lapilli::json::stringify(out, 2), !response.ok());
        } catch (const lapilli::http::FetchError& error) {
            const bool late = error.kind() == lapilli::http::FetchErrorKind::timeout;
            return text_result(std::string("Site coverage failed: ") + (late ? "The operation was aborted due to timeout" : "fetch failed"), true);
        } catch (const std::exception& error) {
            return text_result(std::string("Site coverage failed: ") + error.what(), true);
        }
    }

    Json terminal(const std::string& path, const Json* body) const {
        try {
            const ClientResponse response = options_.fetch(request(body == nullptr ? "GET" : "POST", "/api/v1/terminal" + path, body,
                                                                   {{"content-type", "application/json"}, {"x-excubitor-terminal", "1"}, {"x-excubitor-actor", "mcp"}}, std::chrono::seconds(130)));
            return text_result(lapilli::json::stringify(body_json(response)), !response.ok());
        } catch (const std::exception&) {
            return text_result("Terminal request failed; remote completion is unknown. Do not retry automatically.", true);
        }
    }

    Json aws_compute(const std::string& tool) const {
        std::string path;
        std::optional<Json> body;
        if (tool == "aws_compute_submit") {
            body = arguments_;
        } else if (tool == "aws_compute_list") {
            const auto number = [this](const char* key, const char* fallback) {
                return arguments_.contains(key) ? lapilli::json::stringify(arguments_[key]) : std::string(fallback);
            };
            path = std::string("?active=") + (flag("active") ? "true" : "false") + "&limit=" + number("limit", "50") + "&offset=" + number("offset", "0");
        } else {
            path = "/" + word("operation_id");
            if (tool == "aws_compute_cancel") {
                path += "/cancel";
                body = Json::object();
            }
        }
        try {
            lapilli::http::Headers headers;
            if (body) headers = {{"content-type", "application/json"}, {"x-excubitor-actor", "mcp"}};
            ClientRequest wanted = request(body ? "POST" : "GET", "/api/v1/aws-compute/jobs" + path, body ? &*body : nullptr, std::move(headers), std::chrono::seconds(10));
            wanted.redirect = lapilli::http::RedirectMode::error;
            const ClientResponse response = options_.fetch(wanted);
            return text_result(lapilli::json::stringify(body_json(response)), !response.ok());
        } catch (const std::exception&) {
            return text_result("AWS 計算ジョブ API に接続できません", true);
        }
    }
};

} // namespace

Tools::Tools(ToolOptions options) : options_(std::move(options)) {
    if (!options_.fetch) options_.fetch = [](const ClientRequest& request) { return lapilli::http::fetch(request); };
}

bool Tools::offered(const std::string& name) const {
    if (name.starts_with("excubitor_terminal_")) return options_.terminal;
    if (name.starts_with("excubitor_aws_compute_")) return options_.aws_compute;
    return true;
}

Json Tools::info() const {
    Json out = Json::object();
    out["name"] = "excubitor";
    out["version"] = "0.2.0";
    return out;
}

Json Tools::list() const {
    Json out = Json::array();
    for (const Json& tool : tool_definitions()) {
        if (offered(tool["name"].get<std::string>())) out.push_back(tool);
    }
    return out;
}

Json Tools::call(const std::string& name, const Json* arguments, const std::atomic<bool>* cancel) const {
    const Json* tool = nullptr;
    for (const Json& one : tool_definitions()) {
        if (one["name"] == name && offered(name)) tool = &one;
    }
    if (tool == nullptr) return no_such_tool(name);
    CheckedArguments checked = check_arguments((*tool)["inputSchema"], arguments);
    if (!checked.problems.empty()) return bad_arguments(name, checked.message());
    return Call(options_, name, std::move(checked.values), cancel).run();
}

std::string json_parse_error(const std::string& text) {
    const std::u16string wide = lapilli::text::to_utf16(text);
    const std::size_t start = wide.find_first_not_of(u" \t\r\n");
    if (start == std::u16string::npos) return "Unexpected end of JSON input";
    // V8 names the first letter that cannot start a value and shows up to ten letters on each side of it.
    if (std::u16string_view(u"{[\"-0123456789tfn").find(wide[start]) != std::u16string_view::npos) return "the answer is not valid JSON";
    constexpr std::size_t around = 10;
    std::string shown;
    if (wide.size() <= 2 * around) {
        shown = "\"" + text + "\"";
    } else {
        const std::size_t from = start > around ? start - around : 0;
        const std::size_t to = std::min(start + around, wide.size());
        shown = (from > 0 ? "...\"" : "\"") + lapilli::text::to_utf8(std::u16string_view(wide).substr(from, to - from)) + (to < wide.size() ? "\"..." : "\"");
    }
    return "Unexpected token '" + lapilli::text::to_utf8(std::u16string_view(wide).substr(start, 1)) + "', " + shown + " is not valid JSON";
}

} // namespace excubitor::mcp
