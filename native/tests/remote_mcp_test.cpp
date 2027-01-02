// Domain: mcp-server
// Stage 6b: the MCP server for Duet. fixtures/remote-mcp.json is a whole session with the Node one, step by step
// (scripts/native/make-remote-mcp-fixtures.ts); here the C++ one is asked the same.
#include "remote_mcp/app.hpp"
#include "remote_mcp/policy.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>
#include <lapilli/text.hpp>

#include <map>
#include <regex>

using namespace excubitor;
using namespace excubitor::remote_mcp;

namespace {

const std::string kSecret = "test-client-secret-0123456789abcdef";

Json fixture() { return lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(std::string(EXCUBITOR_NATIVE_FIXTURES) + "/remote-mcp.json"), 16u << 20)); }

/** The key order of an audit line does not matter. */
nlohmann::json unordered(const Json& value) { return nlohmann::json::parse(value.dump()); }

/** Sends a whole request through an App and keeps what it did. */
class Session {
public:
    explicit Session(const Json& section, const Json& answers = Json::object()) : answers_(answers), store_(":memory:", 600, 3600, [this] { return now; }) {
        AppDeps deps;
        deps.config = parse_section(section, test::FakeEnv());
        deps.config.client_secret = kSecret;
        deps.config.excubitor_url = "http://127.0.0.1:1";
        deps.config.concordia_url = "http://127.0.0.1:1";
        deps.config.concordia_caller_token = std::string(32, 'c');
        deps.store = &store_;
        deps.identity = [](const std::optional<std::string>& jwt) {
            if (jwt == "owner-jwt") return Identity{"owner@example.com", ""};
            return Identity{std::nullopt, jwt ? "access_jwt_bad_signature" : "access_jwt_missing"};
        };
        deps.audit = [this](const Json& event) { audits.push_back(event); };
        deps.now_ms = [this] { return now; };
        deps.fetch = [this](const lapilli::http::ClientRequest& request) { return answer_as_excubitor(request); };
        app_ = std::make_unique<App>(std::move(deps));
    }

    long long now = 1'767'225'600'000;
    std::vector<Json> audits;
    std::vector<Json> calls;

    TokenStore& store() { return store_; }

    /** The answer (the event stream, if any, is whole in the body). */
    Response ask(const std::string& method, const std::string& target, const std::map<std::string, std::string>& headers = {}, const std::string& body = "") {
        Request request;
        request.method = method;
        request.target = target;
        const std::size_t mark = target.find('?');
        request.path = target.substr(0, mark);
        request.query = mark == std::string::npos ? "" : target.substr(mark + 1);
        for (const auto& [name, value] : headers) request.headers.emplace_back(name, value);
        request.body = body;
        return app_->answer(request);
    }

private:
    Json answers_;
    TokenStore store_;
    std::unique_ptr<App> app_;

    lapilli::http::ClientResponse answer_as_excubitor(const lapilli::http::ClientRequest& request) {
        const std::string path = request.url.substr(std::string("http://127.0.0.1:1").size());
        const auto header = [&request](const char* name) {
            const auto value = lapilli::http::header_value(request.headers, name);
            return value ? Json(*value) : Json(nullptr);
        };
        Json call = Json::object();
        call["method"] = request.method;
        call["path"] = path;
        call["actor"] = header("x-excubitor-actor");
        call["caller"] = header("x-concordia-remote-caller");
        call["authorization"] = header("authorization");
        call["body"] = request.body;
        calls.push_back(std::move(call));
        lapilli::http::ClientResponse out;
        const std::string key = request.method + " " + path;
        out.status = answers_.contains(key) ? answers_[key][0].get<int>() : 404;
        if (answers_.contains(key)) out.body = answers_[key][1].get<std::string>();
        return out;
    }
};

std::string replaced(std::string text, const std::string& what, const std::string& with) {
    if (what.empty()) return text;
    for (std::size_t at = 0; (at = text.find(what, at)) != std::string::npos; at += with.size()) text.replace(at, what.size(), with);
    return text;
}

std::map<std::string, std::string> headers_of(const Json& step) {
    std::map<std::string, std::string> out;
    if (!step.contains("headers")) return out;
    const Json& headers = step["headers"];
    for (const auto& [name, value] : headers.items()) out[name] = value.get<std::string>();
    return out;
}

const Json kSection = lapilli::json::parse(R"({"public_base_url":"https://mcp.example.com","client_id":"duet-claude-ai","allowed_emails":["owner@example.com"],
    "access":{"team_domain":"team.cloudflareaccess.com","audience":"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"}})");

/** An access token of the owner. */
std::string token_for(Session& session, const std::vector<std::string>& scopes) {
    Grant grant;
    grant.client_id = "duet-claude-ai";
    grant.subject = "owner@example.com";
    grant.scopes = scopes;
    grant.resource = "https://mcp.example.com/mcp";
    return session.store().issue_tokens(grant).access;
}

Json rpc(Session& session, const std::string& token, const std::string& method, const Json& params) {
    Json message = Json::object();
    message["jsonrpc"] = "2.0";
    message["id"] = 1;
    message["method"] = method;
    message["params"] = params;
    const std::map<std::string, std::string> headers = {{"authorization", "Bearer " + token}, {"content-type", "application/json"}, {"accept", "application/json, text/event-stream"}};
    const auto answer = session.ask("POST", "/mcp", headers, lapilli::json::stringify(message));
    LAPILLI_CHECK_EQ(answer.status, 200);
    return lapilli::json::parse(answer.body.substr(answer.body.find("data: ") + 6))["result"];
}

std::string names_of(const Json& list) {
    std::string out;
    for (const Json& tool : list["tools"]) out += (out.empty() ? "" : " ") + tool["name"].get<std::string>();
    return out;
}

Json call_tool(Session& session, const std::string& token, const std::string& name) {
    Json params = Json::object();
    params["name"] = name;
    const Json result = rpc(session, token, "tools/call", params);
    LAPILLI_CHECK(!result.contains("isError"));
    return lapilli::json::parse(result["content"][0]["text"].get<std::string>());
}

} // namespace

LAPILLI_TEST("the whole session goes as with the Node server") {
    const Json data = fixture();
    Session session(data["section"], data["answers"]);
    std::map<std::string, std::string> found;
    std::size_t number = 0;
    for (const Json& row : data["rows"]) {
        const Json& step = row["step"];
        const std::string where = "step " + std::to_string(number++) + " " + step["method"].get<std::string>() + " " + step["path"].get<std::string>().substr(0, 60) + ": ";
        const auto filled = [&found](std::string text) {
            for (const auto& [name, value] : found) text = replaced(text, "{{" + name + "}}", value);
            return text;
        };
        const auto masked = [&found](std::string text) {
            for (const auto& [name, value] : found) text = replaced(text, value, "{{" + name + "}}");
            return text;
        };
        session.now = data["start"].get<long long>() + (step.contains("at") ? step["at"].get<long long>() : 0);
        session.store().set_disabled(step.contains("disabled"));
        session.audits.clear();
        session.calls.clear();
        auto headers = headers_of(step);
        for (auto& [name, value] : headers) value = filled(value);
        const auto answer = session.ask(step["method"].get<std::string>(), filled(step["path"].get<std::string>()), headers, step.contains("body") ? filled(step["body"].get<std::string>()) : "");
        std::map<std::string, std::string> sent;
        for (const auto& [name, value] : answer.headers) sent[lapilli::text::ascii_lower(name)] = value;
        if (step.contains("capture")) {
            const Json& capture = step["capture"];
            const std::string text = sent["location"] + "\n" + answer.body;
            for (const auto& [name, pattern] : capture.items()) {
                std::smatch match;
                if (std::regex_search(text, match, std::regex(pattern.get<std::string>()))) found[name] = match[1];
            }
        }
        const Json& want = row["answer"];
        LAPILLI_CHECK_EQ(where + std::to_string(answer.status), where + std::to_string(want["status"].get<int>()));
        if (step["method"] != "HEAD") LAPILLI_CHECK_EQ(where + masked(answer.body), where + want["body"].get<std::string>());
        for (const char* name : {"location", "www-authenticate", "x-frame-options", "content-security-policy", "pragma", "allow"}) {
            LAPILLI_CHECK_EQ(where + name + "=" + masked(sent[name]), where + name + "=" + (want["headers"].contains(name) ? want["headers"][name].get<std::string>() : ""));
        }
        if (want["body"] != "" && want["headers"].contains("content-type")) {
            LAPILLI_CHECK_EQ(where + lapilli::text::ascii_lower(answer.content_type), where + lapilli::text::ascii_lower(want["headers"]["content-type"].get<std::string>()));
        }
        LAPILLI_CHECK_EQ(where + masked(unordered(Json(session.audits)).dump()), where + unordered(row["audits"]).dump());
        LAPILLI_CHECK_EQ(where + masked(unordered(Json(session.calls)).dump()), where + unordered(row["calls"]).dump());
    }
    LAPILLI_CHECK(number > 150);
}

LAPILLI_TEST("without an allow list every tool only reads") {
    Session session(kSection);
    const std::string token = token_for(session, all_scopes());
    const Json listed = rpc(session, token, "tools/list", Json::object());
    LAPILLI_CHECK_EQ(names_of(listed), std::string("ex_list_services ex_service_status ex_overview ex_recent_problems"));
    for (const Json& tool : listed["tools"]) LAPILLI_CHECK(tool["annotations"]["readOnlyHint"] == true);
    Json params = Json::object();
    params["name"] = "ex_start_service";
    params["arguments"] = Json::object();
    params["arguments"]["code"] = "memoria";
    LAPILLI_CHECK(rpc(session, token, "tools/call", params)["content"][0]["text"] == "MCP error -32602: Tool ex_start_service not found");
    LAPILLI_CHECK(session.calls.empty());
}

LAPILLI_TEST("nothing stops a service from outside, whatever the config says") {
    Json section = kSection;
    section["allowed_services"] = lapilli::json::parse("{\"*\":[\"start\",\"stop\",\"restart\"]}");
    section["spawn"] = lapilli::json::parse("{\"templates\":[\"grok\"],\"projects\":[\"A\",\"B\"]}");
    Session session(section);
    const Json listed = rpc(session, token_for(session, all_scopes()), "tools/list", Json::object());
    LAPILLI_CHECK_EQ(names_of(listed), std::string("ex_list_services ex_service_status ex_overview ex_recent_problems ex_start_service ex_restart_service cc_spawn_session"));
    const std::string text = listed["tools"][6]["description"].get<std::string>();
    LAPILLI_CHECK(text.ends_with("使えるテンプレート: grok。プロジェクト: A, B。"));
}

LAPILLI_TEST("the overview counts and names what should run; the problems carry no log text") {
    Json answers = Json::object();
    const auto put = [&answers](const std::string& key, const std::string& body) {
        answers[key] = Json::array();
        answers[key].push_back(200);
        answers[key].push_back(body);
    };
    put("GET /api/v1/overview", R"({"generated_at":1767225600000,"stale_after_ms":90000,"sites":[{"id":"local","name":"pc","local":true,"connected":true,"stale":false,"checked_at":1767225590000,"services":[
        {"code":"a","name":"A","state":"up","startup":true,"components":[]},
        {"code":"b","name":"B","state":"partial","startup":true,"components":[{"code":"b-web","state":"down"},{"code":"b-api","state":"up"},{"code":"b-old","state":"down","disabled":true}]},
        {"code":"c","name":"C","state":"down","startup":false,"components":[{"code":"c","state":"down"}]}]}]})");
    put("GET /api/v1/error-tasks?state=open", R"({"tasks":[{"id":"1","service_code":"b-api","severity":"critical","summary":"password=abc","log_excerpt":"secret","occurrence_count":3,"first_seen_at":1767225600000,"last_seen_at":1767225601000}]})");
    Session session(kSection, answers);
    const std::string token = token_for(session, {"excubitor.read"});
    const Json overview = call_tool(session, token, "ex_overview");
    const std::string want = "{\"name\":\"pc\",\"local\":true,\"connected\":true,\"stale\":false,\"checked_at\":\"2025-12-31T23:59:50.000Z\",\"services\":{\"up\":1,\"partial\":1,\"down\":1},"
                             "\"needs_attention\":[{\"code\":\"b\",\"name\":\"B\",\"state\":\"partial\",\"not_running\":[\"b-web\"]}]}";
    LAPILLI_CHECK_EQ(lapilli::json::stringify(overview["sites"][0]), want);
    const Json problems = call_tool(session, token, "ex_recent_problems");
    LAPILLI_CHECK_EQ(lapilli::json::stringify(problems), std::string("{\"open\":1,\"problems\":[{\"service\":\"b-api\",\"severity\":\"critical\",\"count\":3,"
                                                                     "\"first_seen_at\":\"2026-01-01T00:00:00.000Z\",\"last_seen_at\":\"2026-01-01T00:00:01.000Z\"}]}"));
}

LAPILLI_TEST("overview keeps unobserved services out of confirmed stops and attention") {
    Json answers = Json::object();
    answers["GET /api/v1/overview"] = Json::array({200, R"({"sites":[
        {"name":"old","local":true,"connected":true,"stale":true,"services":[
            {"code":"old","state":"down","observed":false,"startup":true,"components":[{"code":"old","state":"down","observed":false}]}]},
        {"name":"current","local":false,"connected":true,"stale":false,"services":[
            {"code":"missing","state":"down","observed":false,"startup":true,"components":[{"code":"missing","state":"down","observed":false}]},
            {"code":"failed","state":"down","observed":false,"startup":true,"components":[{"code":"failed","state":"down","observed":true},{"code":"unknown","state":"down","observed":false}]}]}]})"});
    Session session(kSection, answers);
    const Json overview = call_tool(session, token_for(session, {"excubitor.read"}), "ex_overview");
    const auto& old = overview["sites"][0];
    LAPILLI_CHECK_EQ(old["services"]["down"].get<int>(), 0);
    LAPILLI_CHECK_EQ(old["services"]["unknown"].get<int>(), 1);
    LAPILLI_CHECK(old["needs_attention"].empty());
    const auto& current = overview["sites"][1];
    LAPILLI_CHECK_EQ(current["services"]["down"].get<int>(), 1);
    LAPILLI_CHECK_EQ(current["services"]["unknown"].get<int>(), 1);
    LAPILLI_CHECK_EQ(current["needs_attention"].size(), std::size_t{1});
    LAPILLI_CHECK_EQ(current["needs_attention"][0]["not_running"], Json::array({"failed"}));
}

LAPILLI_TEST("a body over 1 MiB is refused") {
    Session session(kSection);
    LAPILLI_CHECK_EQ(session.ask("POST", "/mcp", {}, std::string(1024 * 1024 + 1, 'x')).status, 413);
}

LAPILLI_TEST("the config is read from the file and the environment, and refuses what is missing") {
    const std::string aud(64, 'b');
    const auto problem = [](const std::string& section, const std::map<std::string, std::string>& env) {
        try {
            (void)load_config(lapilli::json::parse(section), test::FakeEnv(env));
        } catch (const std::exception& error) {
            return std::string(error.what());
        }
        return std::string("none");
    };
    const std::string base = "{\"public_base_url\":\"https://mcp.example.com\",\"client_id\":\"duet-claude-ai\"";
    const std::map<std::string, std::string> env = {
        {"EXCUBITOR_REMOTE_MCP_ALLOWED_EMAILS", " Owner@example.com, second@example.com,"},
        {"EXCUBITOR_SERVICE_CONFIG_JSON", "{\"cloudflareAccess\":{\"teamDomain\":\"team.cloudflareaccess.com\",\"audience\":\"" + aud + "\"}}"},
        {"EXCUBITOR_REMOTE_MCP_CLIENT_SECRET", kSecret}, {"EXCUBITOR_REMOTE_MCP_PORT", "17337"}, {"EXCUBITOR_URL", "http://127.0.0.1:17332/"}};
    const Config config = load_config(lapilli::json::parse(base + "}"), test::FakeEnv(env));
    LAPILLI_CHECK((config.allowed_emails == std::vector<std::string>{"Owner@example.com", "second@example.com"}));
    LAPILLI_CHECK_EQ(config.access_audience, aud);
    LAPILLI_CHECK_EQ(config.excubitor_url, std::string("http://127.0.0.1:17332"));
    LAPILLI_CHECK_EQ(config.refresh_token_ttl_sec, 30 * 86400);
    LAPILLI_CHECK_EQ(config.rate_limits.spawn, 3);
    LAPILLI_CHECK_EQ(config.redirect_uris.at(0), std::string("https://claude.ai/api/mcp/auth_callback"));
    LAPILLI_CHECK(!config.concordia_url);
    (void)access_identity(config);

    LAPILLI_CHECK(problem("null", env).find("section is missing") != std::string::npos);
    LAPILLI_CHECK(problem("{\"public_base_url\":\"http://mcp.example.com\",\"client_id\":\"duet-claude-ai\"}", env).find("must be https://") != std::string::npos);
    LAPILLI_CHECK(problem("{\"public_base_url\":\"https://mcp.example.com/\",\"client_id\":\"duet-claude-ai\"}", env).find("must be https://") != std::string::npos);
    LAPILLI_CHECK(problem(base + ",\"allowed_services\":{\"a\":[\"kill\"]}}", env) != "none");
    LAPILLI_CHECK(problem(base + ",\"allowed_services\":{\"A b\":[\"start\"]}}", env) != "none");
    LAPILLI_CHECK(problem(base + ",\"allowed_emails\":[]}", env) != "none");
    LAPILLI_CHECK(problem(base + ",\"spawn\":{\"templates\":[\"t\"],\"projects\":[]}}", env).find("CONCORDIA_REMOTE_CALLER_TOKEN") != std::string::npos);
    for (const auto& [name, value] : env) {
        auto less = env;
        less.erase(name);
        LAPILLI_CHECK(problem(base + "}", less) != "none");
    }
    auto outside = env;
    outside["EXCUBITOR_URL"] = "http://192.168.1.5:17332";
    LAPILLI_CHECK(problem(base + "}", outside).find("loopback") != std::string::npos);
}

LAPILLI_TEST("the store keeps no token, only hashes, and the command line sees the same file") {
    const test::TempDir folder;
    const std::string file = folder.file("data/remote-mcp.sqlite");
    long long now = 1000;
    const auto clock = [&now] { return now; };
    TokenStore server(file, 600, 3600, clock);
    TokenStore command(file, 600, 3600, clock);
    Grant grant;
    grant.client_id = "c";
    grant.subject = "me";
    grant.scopes = {"excubitor.read"};
    grant.resource = "r";
    const IssuedTokens tokens = server.issue_tokens(grant);
    LAPILLI_CHECK(command.count_active().access == 1 && command.count_active().refresh == 1);
    command.set_disabled(true);
    LAPILLI_CHECK(server.disabled());
    LAPILLI_CHECK_EQ(command.revoke_all(), 2);
    LAPILLI_CHECK(!server.verify(tokens.access));
    db::Database raw(file);
    std::string kept;
    for (const db::Row& row : raw.all("SELECT * FROM tokens")) {
        for (const db::Value& value : row) kept += db::as_text(value).value_or("") + "\n";
    }
    LAPILLI_CHECK(!kept.empty());
    LAPILLI_CHECK(kept.find(tokens.refresh.substr(8)) == std::string::npos);
    LAPILLI_CHECK(kept.find(tokens.access.substr(8)) == std::string::npos);
    now += 3'600'001;
    server.purge_expired();
    LAPILLI_CHECK(raw.all("SELECT 1 FROM tokens").empty());
}

LAPILLI_TEST("the answer as the server sends it: no-store unless replaced, the content type set once") {
    Response plain = json_response(Json::object());
    const auto sent = to_server_response(plain);
    LAPILLI_CHECK(lapilli::http::header_value(sent.headers, "cache-control") == std::optional<std::string>("no-store"));
    LAPILLI_CHECK(lapilli::http::header_value(sent.headers, "content-type") == std::optional<std::string>("application/json"));
    Response stream;
    stream.content_type = "text/event-stream";
    stream.headers = {{"Cache-Control", "no-cache, no-transform"}};
    const auto streamed = to_server_response(stream);
    int caches = 0;
    for (const auto& [name, value] : streamed.headers) caches += lapilli::text::ascii_lower(name) == "cache-control";
    LAPILLI_CHECK_EQ(caches, 1);
    LAPILLI_CHECK_EQ(iso_time(1'767'225'600'123), std::string("2026-01-01T00:00:00.123Z"));
}

LAPILLI_TEST("the owner's identity: a bad Access config stops the start, a missing or broken assertion is nobody") {
    Config config = parse_section(kSection, test::FakeEnv());
    const IdentityCheck check = access_identity(config);
    LAPILLI_CHECK(!check(std::nullopt).email);
    LAPILLI_CHECK_EQ(check(std::nullopt).reason, std::string("access_jwt_missing"));
    LAPILLI_CHECK_EQ(check(std::string("not-a-jwt")).reason, std::string("access_jwt_malformed"));
    config.access_team_domain = "example.com";
    bool refused = false;
    try {
        (void)access_identity(config);
    } catch (const std::runtime_error&) {
        refused = true;
    }
    LAPILLI_CHECK(refused);
}

LAPILLI_TEST("an MCP POST needs both media types and JSON, and a notification alone is 202") {
    Session session(kSection);
    const std::string token = token_for(session, {"excubitor.read"});
    const auto plain = session.ask("POST", "/mcp", {{"authorization", "Bearer " + token}, {"content-type", "application/json"}, {"accept", "application/json"}},
                                   R"({"jsonrpc":"2.0","id":1,"method":"ping"})");
    LAPILLI_CHECK_EQ(plain.status, 406);
    const auto notified = session.ask("POST", "/mcp",
                                      {{"authorization", "Bearer " + token}, {"content-type", "application/json"}, {"accept", "application/json, text/event-stream"}},
                                      R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    LAPILLI_CHECK_EQ(notified.status, 202);
    const auto pinged = session.ask("POST", "/mcp",
                                    {{"authorization", "Bearer " + token}, {"content-type", "application/json"}, {"accept", "application/json, text/event-stream"}},
                                    R"({"jsonrpc":"2.0","id":7,"method":"ping"})");
    LAPILLI_CHECK_EQ(pinged.status, 200);
    LAPILLI_CHECK(pinged.body.starts_with("event: message\ndata: "));
}
