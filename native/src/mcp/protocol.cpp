// Domain: mcp-server
// @spec Excubitor の C++ 移行 (native/) / 段6a で変えたもの
#include "mcp/protocol.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <future>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

namespace excubitor::mcp {
namespace {

constexpr std::array<std::string_view, 5> kVersions = {"2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05", "2024-10-07"};
constexpr int kMethodNotFound = -32601;
constexpr int kInternalError = -32603;

/** nullptr when the key is missing. */
const Json* member(const Json& object, const char* key) {
    const auto found = object.find(key);
    return found == object.end() ? nullptr : &*found;
}

/** z.number().int(): a whole number JavaScript holds exactly. */
bool is_whole(const Json& value) {
    if (!value.is_number()) return false;
    const double number = lapilli::json::js_number_value(value);
    return std::trunc(number) == number && std::fabs(number) <= 9007199254740991.0;
}

bool is_id(const Json* value) { return value != nullptr && (value->is_string() || is_whole(*value)); }

/** Has only these keys and says "jsonrpc": "2.0". */
bool is_envelope(const Json& message, std::initializer_list<std::string_view> keys) {
    const Json* version = member(message, "jsonrpc");
    if (version == nullptr || *version != "2.0") return false;
    for (const auto& [key, value] : message.items()) {
        bool known = false;
        for (const std::string_view one : keys) known = known || key == one;
        if (!known) return false;
    }
    return true;
}

/** params or result: an object, its _meta sound. */
bool is_params(const Json& value) {
    if (!value.is_object()) return false;
    const Json* meta = member(value, "_meta");
    if (meta == nullptr) return true;
    if (!meta->is_object()) return false;
    const Json* token = member(*meta, "progressToken");
    if (token != nullptr && !is_id(token)) return false;
    const Json* task = member(*meta, "io.modelcontextprotocol/related-task");
    if (task == nullptr) return true;
    if (!task->is_object()) return false;
    const Json* id = member(*task, "taskId");
    return id != nullptr && id->is_string();
}

bool is_call(const Json& message) {
    const Json* method = member(message, "method");
    const Json* params = member(message, "params");
    return method != nullptr && method->is_string() && (params == nullptr || is_params(*params));
}

/** The problems of a request's params as zod 4 lists them. */
class ParamProblems {
public:
    /** `kind` is object, record or string. False when the value is missing or of another type. */
    bool expect(const Json* value, const std::string& kind, std::vector<std::string> path, bool required = true) {
        if (value == nullptr && !required) return true;
        const bool fits = value != nullptr && (kind == "string" ? value->is_string() : value->is_object());
        if (fits) return true;
        Json problem = Json::object();
        problem["expected"] = kind;
        problem["code"] = "invalid_type";
        problem["path"] = Json::array();
        for (std::string& step : path) problem["path"].push_back(std::move(step));
        problem["message"] = "Invalid input: expected " + kind + ", received " + type_of(value);
        found_.push_back(std::move(problem));
        return false;
    }

    [[nodiscard]] bool none() const { return found_.empty(); }
    [[nodiscard]] std::string text() const { return lapilli::json::stringify(found_, 2); }

private:
    Json found_ = Json::array();

    static std::string type_of(const Json* value) {
        if (value == nullptr) return "undefined";
        if (value->is_null()) return "null";
        if (value->is_array()) return "array";
        if (value->is_object()) return "object";
        if (value->is_string()) return "string";
        return value->is_boolean() ? "boolean" : "number";
    }
};

ParamProblems check_initialize(const Json* params) {
    ParamProblems problems;
    if (!problems.expect(params, "object", {"params"})) return problems;
    problems.expect(member(*params, "protocolVersion"), "string", {"params", "protocolVersion"});
    problems.expect(member(*params, "capabilities"), "object", {"params", "capabilities"});
    const Json* client = member(*params, "clientInfo");
    if (!problems.expect(client, "object", {"params", "clientInfo"})) return problems;
    problems.expect(member(*client, "name"), "string", {"params", "clientInfo", "name"});
    problems.expect(member(*client, "title"), "string", {"params", "clientInfo", "title"}, false);
    problems.expect(member(*client, "version"), "string", {"params", "clientInfo", "version"});
    return problems;
}

ParamProblems check_call(const Json* params) {
    ParamProblems problems;
    if (!problems.expect(params, "object", {"params"})) return problems;
    problems.expect(member(*params, "task"), "object", {"params", "task"}, false);
    problems.expect(member(*params, "name"), "string", {"params", "name"});
    problems.expect(member(*params, "arguments"), "record", {"params", "arguments"}, false);
    return problems;
}

Json with_result(const Json& id, Json result) {
    Json out = Json::object();
    out["result"] = std::move(result);
    out["jsonrpc"] = "2.0";
    out["id"] = id;
    return out;
}

Json with_error(const Json& id, int code, const std::string& message) {
    Json out = Json::object();
    out["jsonrpc"] = "2.0";
    out["id"] = id;
    out["error"] = Json::object();
    out["error"]["code"] = code;
    out["error"]["message"] = message;
    return out;
}

Json initialize_result(const ToolHost& tools, const std::string& wanted) {
    Json out = Json::object();
    out["protocolVersion"] = speaks_version(wanted) ? wanted : std::string(kVersions.front());
    out["capabilities"] = Json::object();
    out["capabilities"]["tools"] = Json::object();
    out["capabilities"]["tools"]["listChanged"] = true;
    out["serverInfo"] = tools.info();
    return out;
}

} // namespace

Json text_result(const std::string& text, bool error) {
    Json item = Json::object();
    item["type"] = "text";
    item["text"] = text;
    Json out = Json::object();
    out["content"] = Json::array();
    out["content"].push_back(std::move(item));
    if (error) out["isError"] = true;
    return out;
}

Json no_such_tool(const std::string& name) { return text_result("MCP error -32602: Tool " + name + " not found", true); }

Json bad_arguments(const std::string& name, const std::string& problems) {
    return text_result("MCP error -32602: Input validation error: Invalid arguments for tool " + name + ": " + problems, true);
}

MessageKind message_kind(const Json& message) {
    if (!message.is_object()) return MessageKind::invalid;
    const Json* id = member(message, "id");
    if (is_envelope(message, {"jsonrpc", "id", "method", "params"})) {
        if (is_call(message)) {
            if (id == nullptr) return MessageKind::notification;
            if (is_id(id)) return MessageKind::request;
        }
        return MessageKind::invalid;
    }
    if (is_envelope(message, {"jsonrpc", "id", "result"})) {
        const Json* result = member(message, "result");
        return is_id(id) && result != nullptr && is_params(*result) ? MessageKind::response : MessageKind::invalid;
    }
    if (is_envelope(message, {"jsonrpc", "id", "error"})) {
        const Json* error = member(message, "error");
        if ((id != nullptr && !is_id(id)) || error == nullptr || !error->is_object()) return MessageKind::invalid;
        const Json* code = member(*error, "code");
        const Json* text = member(*error, "message");
        return code != nullptr && is_whole(*code) && text != nullptr && text->is_string() ? MessageKind::response : MessageKind::invalid;
    }
    return MessageKind::invalid;
}

bool is_initialize(const Json& message) {
    return message_kind(message) == MessageKind::request && message["method"] == "initialize" && check_initialize(member(message, "params")).none();
}

bool speaks_version(std::string_view version) {
    for (const std::string_view one : kVersions) {
        if (one == version) return true;
    }
    return false;
}

std::string spoken_versions() {
    std::string all;
    for (const std::string_view one : kVersions) all += (all.empty() ? "" : ", ") + std::string(one);
    return all;
}

Json answer_request(const ToolHost& tools, const Json& request, const std::atomic<bool>* cancel) {
    const Json& id = request["id"];
    const std::string method = request["method"].get<std::string>();
    const Json* params = member(request, "params");
    try {
        if (method == "ping") return with_result(id, Json::object());
        if (method == "initialize") {
            const ParamProblems problems = check_initialize(params);
            if (!problems.none()) return with_error(id, kInternalError, problems.text());
            return with_result(id, initialize_result(tools, (*params)["protocolVersion"].get<std::string>()));
        }
        if (method == "tools/list") {
            ParamProblems problems;
            if (params != nullptr) problems.expect(member(*params, "cursor"), "string", {"params", "cursor"}, false);
            if (!problems.none()) return with_error(id, kInternalError, problems.text());
            Json listed = Json::object();
            listed["tools"] = tools.list();
            return with_result(id, std::move(listed));
        }
        if (method == "tools/call") {
            if (params != nullptr && member(*params, "task") != nullptr && (*params)["task"].is_object()) {
                return with_error(id, kInternalError, "Server does not support task creation (required for tools/call)");
            }
            const ParamProblems problems = check_call(params);
            if (!problems.none()) return with_error(id, kInternalError, problems.text());
            return with_result(id, tools.call((*params)["name"].get<std::string>(), member(*params, "arguments"), cancel));
        }
    } catch (const std::exception& error) {
        return with_error(id, kInternalError, error.what());
    }
    return with_error(id, kMethodNotFound, "Method not found");
}

void serve_lines(const ToolHost& tools, const std::function<std::optional<std::string>()>& read_line, const std::function<void(const std::string&)>& write) {
    struct Running {
        std::future<void> done;
        /** Set by notifications/cancelled: the request to the backend ends and the answer is dropped. */
        std::shared_ptr<std::atomic<bool>> dropped;
    };
    std::mutex writing;
    std::map<std::string, Running> running;
    const auto forget_finished = [&running] {
        std::erase_if(running, [](const auto& one) { return one.second.done.wait_for(std::chrono::seconds(0)) == std::future_status::ready; });
    };
    while (auto line = read_line()) {
        const auto message = lapilli::json::try_parse(*line, {}, nullptr);
        if (!message) continue;
        const MessageKind kind = message_kind(*message);
        if (kind == MessageKind::notification && (*message)["method"] == "notifications/cancelled") {
            const Json* params = member(*message, "params");
            const Json* id = params == nullptr ? nullptr : member(*params, "requestId");
            if (id == nullptr) continue;
            const auto found = running.find(lapilli::json::stringify(*id));
            if (found != running.end()) *found->second.dropped = true;
        }
        if (kind != MessageKind::request) continue;
        forget_finished();
        const std::string id = lapilli::json::stringify((*message)["id"]);
        // The same id twice at once is the client's mistake; the second waits for the first.
        running.erase(id);
        const auto dropped = std::make_shared<std::atomic<bool>>(false);
        const auto work = [&tools, &writing, &write, dropped, request = Json(*message)] {
            const std::string answer = lapilli::json::stringify(answer_request(tools, request, dropped.get())) + "\n";
            if (*dropped) return;
            const std::lock_guard lock(writing);
            write(answer);
        };
        Running started;
        started.done = std::async(std::launch::async, work);
        started.dropped = dropped;
        running[id] = std::move(started);
    }
}

} // namespace excubitor::mcp
