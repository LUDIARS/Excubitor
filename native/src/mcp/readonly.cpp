// Domain: mcp-server
#include "mcp/readonly.hpp"
#include "supervisor/loopback_http.hpp"
#include <cmath>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <optional>

namespace excubitor::mcp {
namespace {
using lapilli::Json;
using lapilli::json::stringify;
struct Tool { const char* name; const char* path; const char* description; };
constexpr Tool tools[] = {
    {"excubitor_list_services", "/api/v1/services",
     "LUDIARS 全サービスの一覧と死活 state (running/stopped/crashed/unknown)、 port、 git を返す。"},
    {"excubitor_ports", "/api/v1/ports",
     "ポート占有・衝突レポート (catalog 宣言 port の重複、 LISTEN 占有、 foreign 衝突)。"},
    {"excubitor_memory_summary", "/api/v1/memory/summary",
     "メモリ + CPU 監視サマリ。 各サービス / WSL / マシン全体 (host) の RSS・CPU%・リーク判定。"},
};

Json error(const Json& id, int code, const char* message) {
    return Json{{"jsonrpc","2.0"},{"error",{{"code",code},{"message",message}}},{"id",id}};
}

Json content(std::string text, bool failed = false) {
    Json result{{"content", Json::array({Json{{"type","text"},{"text",std::move(text)}}})}};
    if (failed) result["isError"] = true;
    return result;
}

constexpr auto job_tool = "excubitor_aws_compute_list";

constexpr auto status_tool = "excubitor_aws_compute_status";

// Keep the exact spelling for the journal's case-sensitive lookup.
bool operation_uuid(std::string_view value) {
    if (value.size()!=36) return false;
    for (size_t i=0; i<value.size(); ++i) {
        if (i==8 || i==13 || i==18 || i==23) {
            if (value[i]!='-') return false;
        } else if (std::string_view("0123456789abcdefABCDEF").find(value[i])==value.npos) return false;
    }
    return true;
}

Json list(bool jobs, bool status) {
    Json result = Json::array();
    for (const auto& tool : tools) {
        result.push_back(Json{{"name",tool.name},{"description",tool.description},
                              {"inputSchema",{{"type","object"},{"properties",Json::object()},
                                              {"additionalProperties",false}}}});
    }
    if (jobs) {
        Json properties{
            {"active", {{"type","boolean"}}},
            {"limit", {{"type","integer"},{"minimum",1},{"maximum",100}}},
            {"offset", {{"type","integer"},{"minimum",0},{"maximum",1000000}}}};
        result.push_back(Json{{"name",job_tool},{"description","AWS 計算ジョブの履歴を取得する。"},
            {"inputSchema",{{"type","object"},{"properties",properties},{"additionalProperties",false}}}});
    }
    if (status) {
        Json schema={{"type","object"},{"additionalProperties",false},
                     {"required",Json::array({"operation_id"})}};
        schema["properties"]["operation_id"]=Json{{"type","string"},{"format","uuid"}};
        result.push_back(Json{{"name",status_tool},{"description","AWS 計算ジョブの観測結果と解放状態を取得する。"},
                              {"inputSchema",schema}});
    }
    return Json{{"tools",std::move(result)}};
}

bool valid_id(const Json& id) {
    if (id.is_string()) return true;
    if (!id.is_number()) return false;
    const double n = id.get<double>();
    return n >= -9007199254740991.0 && n <= 9007199254740991.0 && std::trunc(n) == n;
}

constexpr size_t max_bytes = 64 * 1024;
enum class Phase { initial, negotiated, ready, stateless };

std::optional<Json> dispatch(std::string_view body, const Read& read, Phase& phase, const JobList& jobs = {}, const JobStatus& status = {}) {
    const auto input = lapilli::json::try_parse(body, lapilli::json::JsonLimits{max_bytes, 2048, 24});
    if (!input) return error(nullptr, -32700, "Parse error");
    const auto& rpc = *input;
    if (!rpc.is_object() || !rpc.contains("jsonrpc") || rpc.at("jsonrpc") != "2.0" ||
        !rpc.contains("method") || !rpc.at("method").is_string() || rpc.contains("result") || rpc.contains("error"))
        return error(nullptr, -32600, "Invalid Request");
    const auto method = rpc.at("method").get<std::string>();
    const auto params = rpc.contains("params") ? rpc.at("params") : Json::object();
    if (!rpc.contains("id")) {
        if (method == "notifications/initialized" && params.is_object() && phase == Phase::negotiated)
            phase = Phase::ready;
        return std::nullopt; // Never execute calls disguised as notifications.
    }
    const auto& id = rpc.at("id");
    if (!valid_id(id)) return error(nullptr, -32600, "Invalid Request");
    const auto invalid = [&] { return error(id, -32602, "Invalid params"); };
    const auto success = [&](Json value) { return Json{{"jsonrpc","2.0"},{"result",std::move(value)},{"id",id}}; };
    if (!params.is_object()) return invalid();
    if (method == "ping") return success(Json::object());
    if (method == "initialize") {
        if (phase != Phase::initial && phase != Phase::stateless) return error(id, -32600, "Already initialized");
        if (!params.contains("protocolVersion") || !params.at("protocolVersion").is_string() ||
            !params.contains("capabilities") || !params.at("capabilities").is_object() ||
            !params.contains("clientInfo") || !params.at("clientInfo").is_object()) return invalid();
        const auto& client = params.at("clientInfo");
        for (auto key : {"name","version"}) if (!client.contains(key) || !client.at(key).is_string()) return invalid();
        if (phase == Phase::initial) phase = Phase::negotiated;
        return success(Json{{"protocolVersion","2025-06-18"},{"capabilities",{{"tools",Json::object()}}},
                            {"serverInfo",{{"name","excubitor"},{"version","0.2.0"}}}});
    }
    if (phase != Phase::ready && phase != Phase::stateless) return error(id, -32002, "Not initialized");
    if (method == "tools/list") return params.contains("cursor") ? invalid() : success(list(bool(jobs),bool(status)));
    if (method != "tools/call") return error(id, -32601, "Method not found");
    if (status && params.contains("name") && params.at("name")==status_tool) {
        if (!params.contains("arguments")) return invalid();
        const auto& args=params.at("arguments");
        if (!args.is_object() || args.size()!=1 || !args.contains("operation_id") ||
            !args.at("operation_id").is_string()) return invalid();
        const auto& operation=args.at("operation_id").get_ref<const std::string&>();
        if (!operation_uuid(operation)) return invalid();
        try {
            auto item=status(operation);
            if (item.status==200 && item.body.is_object() && item.body.contains("operation_id") &&
                item.body.at("operation_id")==operation)
                return success(content(stringify(item.body)));
            if (item.status==404)
                return success(content(R"({"error":"job_not_found"})",true));
            if (item.status==500)
                return success(content(R"({"error":"aws_compute_internal_error"})",true));
        } catch (const std::exception&) {
            // No transport details or raw error bodies in MCP.
        }
        return success(content("AWS 計算ジョブ API に接続できません",true));
    }
    if (jobs && params.contains("name") && params.at("name")==job_tool) {
        const auto args=params.contains("arguments") ? params.at("arguments") : Json::object();
        if (!args.is_object()) return invalid();
        bool active=false;
        int limit=50, offset=0;
        for (auto it=args.begin(); it!=args.end(); ++it) {
            if (it.key()=="active") {
                if (!it->is_boolean()) return invalid();
                active=it->get<bool>();
                continue;
            }
            const bool size=it.key()=="limit";
            if ((!size && it.key()!="offset") || !it->is_number()) return invalid();
            const double n=it->get<double>();
            if (n!=std::trunc(n) || n<(size?1:0) || n>(size?100:1000000)) return invalid();
            (size?limit:offset)=static_cast<int>(n);
        }
        try {
            const auto page=jobs(active,limit,offset);
            if (page.status==200 && page.body.is_object() && page.body.contains("jobs") &&
                page.body.at("jobs").is_array())
                return success(content(stringify(page.body)));
            if (page.status==500)
                return success(content(R"({"error":"aws_compute_internal_error"})",true));
        } catch (const std::exception&) {
            // Do not propagate storage or transport details.
        }
        return success(content("AWS 計算ジョブ API に接続できません",true));
    }
    if (!params.contains("name") || !params.at("name").is_string() ||
        (params.contains("arguments") && params.at("arguments") != Json::object())) return invalid();
    for (const auto& tool : tools) {
        if (params.at("name") != tool.name) continue;
        try {
            auto snapshot = read(tool.path);
            if (snapshot.status < 200 || snapshot.status >= 300) {
                return success(content(std::string("error: GET ") + tool.path + " → " + std::to_string(snapshot.status), true));
            }
            return success(content(stringify(snapshot.body, 2)));
        } catch (const std::exception&) {
            return success(content("error: backend unavailable", true));
        }
    }
    return invalid();
}
} // namespace

std::string Stdio::line(Admission admission, std::string_view record, const Read& read) {
    if (!admission.authorized || !admission.owns_transport) {
        stage_ = Stage::initial;
        return stringify(error(nullptr, -32000, "Access denied")) + "\n";
    }
    if (!record.ends_with('\n')) return stringify(error(nullptr, -32700, "Parse error")) + "\n";
    record.remove_suffix(1);
    if (record.ends_with('\r')) record.remove_suffix(1);
    if (record.find_first_of("\r\n") != std::string_view::npos)
        return stringify(error(nullptr, -32700, "Parse error")) + "\n";
    auto phase = stage_ == Stage::initial ? Phase::initial : stage_ == Stage::negotiated ? Phase::negotiated : Phase::ready;
    auto reply = dispatch(record, read, phase);
    stage_ = phase == Phase::initial ? Stage::initial : phase == Phase::negotiated ? Stage::negotiated : Stage::ready;
    return reply ? stringify(*reply) + "\n" : "";
}

bool serve_stdio(std::istream& input, std::ostream& output, std::uint16_t port,
                 const CheckAdmission& check) {
    if (!port || !check) return false;
    Stdio session;
    const auto permitted = [&] {
        const auto grant = check();
        return grant.authorized && grant.owns_transport;
    };
    const Read fetch = [&](std::string_view path) -> Snapshot {
        // dispatch selects only literal GET routes. Never accept a URL, header
        // or port from a caller, and never follow a redirect.
        if (!permitted()) throw std::runtime_error("revoked");
        const auto reply = supervisor::loopback_get(port, std::string(path), std::chrono::seconds(5));
        if (!reply) throw std::runtime_error("unavailable");
        if (!reply->ok()) return {reply->status, nullptr};
        return {reply->status, lapilli::json::parse(reply->body, {1u << 20, 131072, 48})};
    };
    try {
        std::string record;
        bool overflow = false;
        char byte;
        while (input.get(byte)) {
            if (byte != '\n') {
                // Allow one extra byte for CRLF. Discard the rest of a long
                // record through its LF so a suffix cannot become a command.
                if (record.size() <= max_bytes) record.push_back(byte);
                else overflow = true;
                continue;
            }
            if (overflow) record.clear();
            record.push_back('\n');
            const auto grant = check();
            auto reply = session.line(grant, record, fetch);
            // A slow read can outlive its admission. Drop the whole reply and
            // invalidate negotiation before releasing anything to the stream.
            if (grant.authorized && grant.owns_transport && !permitted())
                reply = session.line({}, {}, fetch);
            if (!reply.empty() && !(output << reply << std::flush)) return false;
            record.clear();
            overflow = false;
        }
        return input.eof() && !input.bad() && record.empty() && !overflow;
    } catch (const std::exception&) {
        return false;
    }
}

Response http(Admission admission, HttpRequest request, const Read& read, const JobList& jobs, const JobStatus& status) {
    constexpr auto json = "application/json";
    if (!admission.authorized) return {403, json, R"({"error":"forbidden"})"};
    if (!admission.owns_transport) return {503, json, R"({"error":"not_owner"})"};
    if (request.method != "POST")
        return method_not_allowed();
    if (!request.json_content) return {415, json, R"({"error":"json_required"})"};
    if (!request.accepts_json_and_sse) return {406, json, stringify(error(nullptr,-32000,"Not Acceptable"))};
    if (request.body.size() > max_bytes) return {413, json, stringify(error(nullptr,-32600,"Request too large"))};
    Phase phase = Phase::stateless;
    auto reply = dispatch(request.body, read, phase, jobs, status);
    if (!reply) return {202, "", ""};
    if (reply->contains("error") && reply->at("id").is_null()) return {400, json, stringify(*reply)};
    return {200, "text/event-stream", "event: message\ndata: " + stringify(*reply) + "\n\n"};
}
} // namespace excubitor::mcp
