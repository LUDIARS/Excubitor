// Domain: mcp-server
// Stage 6a: the MCP server. fixtures/mcp.json holds what the Node one (the MCP SDK) answered to each message and what it asked
// the backend meanwhile (scripts/native/make-mcp-fixtures.ts).
#include "backend/mcp_routes.hpp"
#include "mcp/arguments.hpp"
#include "mcp/mcp_json.hpp"
#include "mcp/tools.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>

#include <atomic>
#include <deque>
#include <map>
#include <thread>

using namespace excubitor;
using excubitor::mcp::Json;

namespace {

Json fixture() { return lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(std::string(EXCUBITOR_NATIVE_FIXTURES) + "/mcp.json"), 16u << 20)); }

/** Collects a streamed answer. */
class Collected final : public backend::StreamWriter {
public:
    std::string text;
    bool here = true;
    bool write(std::string_view piece) override {
        text += piece;
        return here;
    }
    bool open() override { return here; }
};

/** The backend of the fixture: tells what it was asked and answers as the Node one's did. */
struct Backend {
    std::vector<Json> calls;
    lapilli::http::ClientResponse answer(const lapilli::http::ClientRequest& request) {
        const std::string path = request.url.substr(std::string("http://127.0.0.1:17332").size());
        const auto header = [&request](const char* name) {
            const auto value = lapilli::http::header_value(request.headers, name);
            return value ? Json(*value) : Json(nullptr);
        };
        Json call = Json::object();
        call["method"] = request.method;
        call["path"] = path;
        call["actor"] = header("x-excubitor-actor");
        call["terminal"] = header("x-excubitor-terminal");
        call["type"] = header("content-type");
        call["body"] = request.body;
        calls.push_back(std::move(call));
        lapilli::http::ClientResponse out;
        const std::string all = path + request.body;
        out.status = all.find("refused") != std::string::npos ? 409 : 200;
        Json body = Json::object();
        body["path"] = path;
        body["list"] = lapilli::json::parse("[1,{\"a\":null}]");
        out.body = all.find("text") != std::string::npos ? "plain words" : lapilli::json::stringify(body);
        return out;
    }
};

backend::LocalRequest post_of(const std::string& body, const Json& headers) {
    backend::LocalRequest request;
    request.method = "POST";
    request.target = "/mcp";
    request.path = "/mcp";
    request.remote_address = "127.0.0.1";
    request.body = body;
    std::map<std::string, std::string> all = {{"host", "127.0.0.1:17332"}, {"content-type", "application/json"}, {"accept", "application/json, text/event-stream"}};
    for (const auto& [name, value] : headers.items()) all[name] = value.get<std::string>();
    for (const auto& [name, value] : all) request.headers.emplace_back(name, value);
    return request;
}

backend::ApiRouter router_of(std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch, std::chrono::milliseconds keep_alive) {
    backend::ApiRouterOptions options;
    options.log = [](int, const std::string&, const Json&) {};
    options.new_id = [] { return std::string("id"); };
    options.now_ms = [] { return 0LL; };
    backend::ApiRouter router(std::move(options));
    backend::McpRoutesDeps deps;
    deps.base_url = "http://127.0.0.1:17332";
    deps.fetch = std::move(fetch);
    deps.keep_alive = keep_alive;
    backend::add_mcp_routes(router, std::move(deps));
    return router;
}

} // namespace

LAPILLI_TEST("every message is answered as by the Node server, with the same requests to the backend") {
    const Json rows = fixture();
    LAPILLI_CHECK(rows.size() > 100);
    std::size_t guarded = 0;
    for (const Json& row : rows) {
        const std::string body = row.contains("raw") ? row["raw"].get<std::string>() : lapilli::json::stringify(row["body"]);
        Backend asked;
        const auto router = router_of([&asked](const lapilli::http::ClientRequest& request) { return asked.answer(request); }, std::chrono::seconds(15));
        const auto answer = router.handle(post_of(body, row["headers"]));
        LAPILLI_CHECK(answer.has_value());
        const Json& want = row["answer"];
        // The browser guard stands in front of /mcp in both, but not in the fixture's server.
        if ((answer->status == 415 || answer->status == 403) && answer->body.find("jsonrpc") == std::string::npos) {
            ++guarded;
            LAPILLI_CHECK(want["status"] == 415 || row["headers"].contains("origin"));
            continue;
        }
        Collected streamed;
        if (answer->stream) answer->stream(streamed);
        const std::string got = answer->stream ? streamed.text : answer->body;
        LAPILLI_CHECK_EQ(body + " -> " + got, body + " -> " + want["body"].get<std::string>());
        LAPILLI_CHECK(answer->status == want["status"].get<int>());
        LAPILLI_CHECK(answer->content_type == want["type"].get<std::string>());
        LAPILLI_CHECK(lapilli::json::stringify(Json(asked.calls)) == lapilli::json::stringify(row["calls"]));
    }
    LAPILLI_CHECK(guarded < 5);
}

LAPILLI_TEST("the SSH and AWS tools are only for this machine") {
    const auto names = [](const std::string& header, const std::string& value) {
        const auto router = router_of({}, std::chrono::seconds(15));
        Json headers = Json::object();
        if (!header.empty()) headers[header] = value;
        const auto answer = router.handle(post_of("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}", headers));
        Collected streamed;
        answer->stream(streamed);
        return std::string(streamed.text.find("excubitor_terminal_exec") != std::string::npos ? "ssh " : "") +
               (streamed.text.find("excubitor_aws_compute_submit") != std::string::npos ? "aws" : "");
    };
    LAPILLI_CHECK(names("", "") == "ssh aws");
    LAPILLI_CHECK(names("origin", "http://127.0.0.1:17332") == "ssh aws");
    LAPILLI_CHECK(names("x-forwarded-for", "10.0.0.1") == "ssh ");
    LAPILLI_CHECK(names("cf-connecting-ip", "10.0.0.1") == "ssh ");
}

LAPILLI_TEST("GET and DELETE have nothing to answer") {
    const auto router = router_of({}, std::chrono::seconds(15));
    for (const char* method : {"GET", "DELETE"}) {
        auto request = post_of("", Json::object());
        request.method = method;
        const auto answer = router.handle(request);
        LAPILLI_CHECK(answer && answer->status == 405);
        const std::string want = "{\"jsonrpc\":\"2.0\",\"error\":{\"code\":-32000,\"message\":\"Method not allowed (stateless MCP: POST のみ)\"},\"id\":null}";
        LAPILLI_CHECK(answer->body == want);
    }
}

LAPILLI_TEST("a tool that takes long keeps the stream alive, and a client that left ends its request") {
    const auto slow = [](const lapilli::http::ClientRequest& request) -> lapilli::http::ClientResponse {
        for (int i = 0; i < 40; ++i) {
            if (request.cancel != nullptr && *request.cancel) throw lapilli::http::FetchError(lapilli::http::FetchErrorKind::cancelled, "cancelled");
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        lapilli::http::ClientResponse out;
        out.status = 200;
        out.body = "{}";
        return out;
    };
    const auto router = router_of(slow, std::chrono::milliseconds(50));
    const auto request = post_of("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"excubitor_ports\",\"arguments\":{}}}", Json::object());
    Collected staying;
    router.handle(request)->stream(staying);
    LAPILLI_CHECK(staying.text.starts_with(": keepalive\n\n"));
    LAPILLI_CHECK(staying.text.find("\"text\":\"{}\"") != std::string::npos);
    Collected gone;
    gone.here = false;
    router.handle(request)->stream(gone);
    LAPILLI_CHECK(gone.text.find("fetch failed") != std::string::npos);
}

LAPILLI_TEST("over stdio every request gets one line, notifications none, a cancelled one none") {
    std::atomic<bool> go{false};
    std::atomic<int> stopped{0};
    mcp::ToolOptions options;
    options.base_url = "http://127.0.0.1:17332";
    options.fetch = [&go, &stopped](const lapilli::http::ClientRequest& request) -> lapilli::http::ClientResponse {
        while (!go && !*request.cancel) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (*request.cancel) ++stopped;
        throw lapilli::http::FetchError(lapilli::http::FetchErrorKind::connect, "refused");
    };
    const mcp::Tools tools(std::move(options));
    std::deque<std::string> lines = {
        "{\"jsonrpc\":\"2.0\",\"id\":\"slow\",\"method\":\"tools/call\",\"params\":{\"name\":\"excubitor_ports\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"name\":\"excubitor_ports\",\"arguments\":{}}}",
        "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/cancelled\",\"params\":{\"requestId\":7}}",
        "no JSON", "[]", "", "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}\r",
    };
    std::vector<std::string> written;
    std::atomic<int> count{0};
    const auto read_line = [&lines, &go, &count]() -> std::optional<std::string> {
        if (lines.empty()) {
            for (int i = 0; i < 500 && count == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
            go = true;
            return std::nullopt;
        }
        std::string line = lines.front();
        lines.pop_front();
        return line;
    };
    mcp::serve_lines(tools, read_line, [&written, &count](const std::string& line) {
        written.push_back(line);
        ++count;
    });
    LAPILLI_CHECK(written.size() == 2);
    LAPILLI_CHECK_EQ(stopped.load(), 1);
    LAPILLI_CHECK(written[0] == "{\"result\":{},\"jsonrpc\":\"2.0\",\"id\":1}\n");
    LAPILLI_CHECK(written[1].find("Excubitor backend (http://127.0.0.1:17332) に接続できません: fetch failed") != std::string::npos);
    LAPILLI_CHECK(written[1].ends_with("\"isError\":true},\"jsonrpc\":\"2.0\",\"id\":\"slow\"}\n"));
}

LAPILLI_TEST("dates and ids are read as zod reads them") {
    for (const char* text : {"2026-01-01T00:00:00Z", "2024-02-29T23:59Z", "2000-02-29T00:00:00.123456+0900", "2026-12-31T00:00:00-09:30"}) LAPILLI_CHECK(mcp::is_offset_datetime(text));
    for (const char* text : {"2026-02-29T00:00:00Z", "1900-02-29T00:00:00Z", "2026-01-01T24:00:00Z", "2026-01-01T00:00:00", "2026-01-01T00:00:00.Z", "2026-01-01 00:00:00Z", "2026-01-01T00:00:00+9", "2026-13-01T00:00Z", ""}) {
        LAPILLI_CHECK(!mcp::is_offset_datetime(text));
    }
    LAPILLI_CHECK(mcp::json_parse_error("<!DOCTYPE html><html>") == "Unexpected token '<', \"<!DOCTYPE \"... is not valid JSON");
    LAPILLI_CHECK(mcp::json_parse_error("          xabcdefghijklmnop") == "Unexpected token 'x', \"          xabcdefghi\"... is not valid JSON");
    LAPILLI_CHECK(mcp::json_parse_error(" ") == "Unexpected end of JSON input");
}

LAPILLI_TEST(".mcp.json gets this backend's entry and keeps the others") {
    const test::TempDir folder;
    const std::string file = folder.file(".mcp.json");
    const auto text = [&file] { return lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(file), 1u << 20); };
    const std::string entry = "    \"excubitor\": {\n      \"type\": \"http\",\n      \"url\": \"http://127.0.0.1:17332/mcp\"\n    }";
    LAPILLI_CHECK(mcp::reconcile_mcp_json(folder.str(), 17332).changed);
    LAPILLI_CHECK(text() == "{\n  \"mcpServers\": {\n" + entry + "\n  }\n}\n");
    LAPILLI_CHECK(mcp::reconcile_mcp_json(folder.str(), 17332).reason == "up_to_date");
    const std::string old = "{\"x\":1,\"mcpServers\":{\"excubitor\":{\"command\":\"npx\"},\"other\":{\"command\":\"o\"}}}";
    lapilli::fs::write_file(lapilli::fs::from_utf8(file), old);
    LAPILLI_CHECK(mcp::reconcile_mcp_json(folder.str(), 17332).reason == "updated");
    LAPILLI_CHECK(text() == "{\n  \"x\": 1,\n  \"mcpServers\": {\n" + entry + ",\n    \"other\": {\n      \"command\": \"o\"\n    }\n  }\n}\n");
    lapilli::fs::write_file(lapilli::fs::from_utf8(file), "{ no");
    const auto broken = mcp::reconcile_mcp_json(folder.str(), 17332);
    LAPILLI_CHECK(!broken.changed && broken.reason == "parse_error");
    LAPILLI_CHECK(text() == "{ no");
}

LAPILLI_TEST("a change that got no answer is unknown; only one that never left is a failed connection") {
    const auto say = [](lapilli::http::FetchErrorKind kind, const std::string& name, const Json& arguments) {
        mcp::ToolOptions options;
        options.base_url = "http://127.0.0.1:17332";
        options.fetch = [kind](const lapilli::http::ClientRequest&) -> lapilli::http::ClientResponse { throw lapilli::http::FetchError(kind, "x"); };
        const Json said = mcp::Tools(std::move(options)).call(name, &arguments, nullptr);
        LAPILLI_CHECK_EQ(said["isError"], Json(true));
        return said["content"][0]["text"].get<std::string>();
    };
    const Json restart{{"code", "web"}, {"action", "restart"}};
    using Kind = lapilli::http::FetchErrorKind;
    for (const Kind kind : {Kind::timeout, Kind::protocol}) {
        LAPILLI_CHECK(say(kind, "excubitor_control_service", restart).find("結果は不明") != std::string::npos);
        LAPILLI_CHECK(say(kind, "excubitor_ports", Json::object()).find("時間内に答えがありません") != std::string::npos);
    }
    LAPILLI_CHECK(say(Kind::connect, "excubitor_control_service", restart).find("接続できません") != std::string::npos);
}
