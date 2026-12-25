// Domain: cf-tunnel
// Stage 5h: the Cloudflare broker. native/tests/fixtures/cloudflare.json holds requests, a made-up Cloudflare and what the Node routes
// answered and asked for (scripts/native/make-cloudflare-fixtures.ts); the C++ routes must do the same.
#include "backend/cf_tunnel_routes.hpp"
#include "support/test_support.hpp"

#include <lapilli/test/check.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

using namespace excubitor;
using lapilli::Json;
namespace json = lapilli::json;

namespace {

backend::ApiRouterOptions router_options() {
    backend::ApiRouterOptions options;
    options.log = [](int, const std::string&, const Json&) {};
    options.new_id = [] { return std::string("id"); };
    options.now_ms = [] { return 0LL; };
    return options;
}

struct Site {
    test::FakeEnv env{{{"EXCUBITOR_CF_API_TOKEN", "made-up-token"}, {"EXCUBITOR_CF_ACCOUNT_ID", std::string(32, 'a')}}};
    Json answers = Json::object();
    std::map<std::string, std::size_t> asked;
    Json calls = Json::array();
    Json stored = Json::object();
    std::map<std::string, Json> runtime;
    std::string route_refusal;
    std::string runtime_refusal;
    std::function<void()> on_answer;
    backend::ApiRouter router{router_options()};

    Site() {
        backend::CfTunnelDeps deps;
        deps.env = &env;
        deps.vault_values = [this](const std::vector<std::string>&) { return stored; };
        deps.allowed = [] { return std::vector<std::string>{"app.example.com", "deep.sub.example.com"}; };
        deps.runtime_config = [this](const std::string& service) {
            if (!runtime_refusal.empty()) throw std::runtime_error(runtime_refusal);
            return runtime.contains(service) ? std::optional(runtime[service]) : std::nullopt;
        };
        deps.save_runtime_config = [this](const std::string& service, const std::optional<Json>& value) {
            if (value) runtime[service] = *value;
            else runtime.erase(service);
            Json keys = Json::array();
            if (value) {
                for (const auto& item : value->items()) keys.push_back(item.key());
            }
            return Json{{"configured", value.has_value()}, {"keys", keys}};
        };
        deps.check_route = [this](const std::string&, const std::string&) {
            if (!route_refusal.empty()) throw std::runtime_error(route_refusal);
        };
        deps.fetch = [this](const lapilli::http::ClientRequest& request) { return answer(request); };
        deps.log = [](const std::string&, int, const std::string&, const Json&) {};
        backend::add_cf_tunnel_routes(router, std::move(deps));
    }

    lapilli::http::ClientResponse answer(const lapilli::http::ClientRequest& request) {
        if (on_answer) on_answer();
        LAPILLI_CHECK_EQ(lapilli::http::header_value(request.headers, "authorization").value_or(""), "Bearer made-up-token");
        const std::string base = "https://api.cloudflare.com/client/v4";
        LAPILLI_CHECK(request.url.starts_with(base));
        const std::string key = request.method + " " + request.url.substr(base.size());
        calls.push_back(Json{{"call", key}, {"body", request.body.empty() ? Json(nullptr) : json::parse(request.body)}});
        lapilli::http::ClientResponse out;
        out.status = 200;
        LAPILLI_CHECK(answers.contains(key));
        Json result = answers[key];
        if (result.is_object() && result.contains("sequence")) {
            const Json sequence = result["sequence"];
            result = sequence[std::min(asked[key]++, sequence.size() - 1)];
        }
        if (result.is_object() && result.contains("text")) {
            out.status = result["status"].get<int>();
            out.body = result["text"].get<std::string>();
        } else {
            out.body = json::stringify(Json{{"success", true}, {"result", result}});
        }
        return out;
    }

    backend::LocalResponse ask(const std::string& method, const std::string& target, const std::string& body) {
        backend::LocalRequest request;
        request.method = method;
        const auto mark = target.find('?');
        request.path = target.substr(0, mark);
        request.query = mark == std::string::npos ? "" : target.substr(mark + 1);
        request.body = body;
        request.headers = {{"host", "127.0.0.1"}, {"content-type", "application/json"}};
        return router.handle(request).value();
    }
};

} // namespace

LAPILLI_TEST("every request is answered, and asked of Cloudflare, as by Node") {
    const Json fixture = json::parse(test::fixture("cloudflare.json"));
    LAPILLI_CHECK(fixture["cases"].size() > 60);
    for (const Json& item : fixture["cases"]) {
        Site site;
        site.answers = fixture["base"];
        for (const auto& own : item["answers"].items()) site.answers[own.key()] = own.value();
        const auto response = site.ask(item["method"].get<std::string>(), item["path"].get<std::string>(), item["body"].get<std::string>());
        const std::string name = item["name"].get<std::string>() + ": ";
        LAPILLI_CHECK_EQ(name + std::to_string(response.status), name + std::to_string(item["status"].get<int>()));
        LAPILLI_CHECK_EQ(name + response.body, name + json::stringify(item["answer"]));
        LAPILLI_CHECK_EQ(name + json::stringify(site.calls), name + json::stringify(item["calls"]));
    }
}

LAPILLI_TEST("the credentials: from the environment, else the Vault, else a word on what is missing") {
    const Json fixture = json::parse(test::fixture("cloudflare.json"));
    Site site;
    site.answers = fixture["base"];
    site.env.set("EXCUBITOR_CF_API_TOKEN", " ");
    const auto message = [&site] { return json::parse(site.ask("GET", "/api/v1/cf-access/policies", "").body)["message"].get<std::string>(); };
    LAPILLI_CHECK_EQ(message(), "Cloudflare API 資格情報が未設定: Excubitor の Vault (WebUI「環境変数」) に CF_API_TOKEN (または EXCUBITOR_CF_API_TOKEN) を登録する");
    site.env.set("EXCUBITOR_CF_ACCOUNT_ID", "");
    LAPILLI_CHECK(message().find("EXCUBITOR_CF_API_TOKEN) / CF_ACCOUNT_ID") != std::string::npos);
    site.stored = Json{{"CF_API_TOKEN", "made-up-token"}, {"CF_ACCOUNT_ID", std::string(32, 'a')}};
    LAPILLI_CHECK_EQ(site.ask("GET", "/api/v1/cf-access/policies", "").status, 200);
}

LAPILLI_TEST("a guarded route is refused before Cloudflare is asked, and a value of another type is no failure of ours") {
    Site site;
    site.route_refusal = "protected hostname must route through the intrusion gateway";
    const auto response = site.ask("POST", "/api/v1/cf-tunnel/routes", R"({"hostname":"app.example.com","service":"x"})");
    LAPILLI_CHECK_EQ(response.status, 502);
    LAPILLI_CHECK_EQ(json::parse(response.body)["message"].get<std::string>(), site.route_refusal);
    LAPILLI_CHECK(site.calls.empty());
    const auto odd = site.ask("POST", "/api/v1/cf-tunnel/routes/remove", R"({"hostname":"app.example.com","path":5})");
    LAPILLI_CHECK_EQ(odd.status, 400);
}

LAPILLI_TEST("what a service has beside Access stays") {
    const Json fixture = json::parse(test::fixture("cloudflare.json"));
    Site site;
    site.answers = fixture["base"];
    site.runtime["web"] = Json{{"other", 1}};
    LAPILLI_CHECK_EQ(site.ask("POST", "/api/v1/cf-access/apps", R"({"hostname":"app.example.com","name":"App","policy_id":"p1","service":"web"})").status, 200);
    LAPILLI_CHECK_EQ(json::stringify(site.runtime["web"]), "{\"other\":1,\"cloudflareAccess\":{\"teamDomain\":\"team.cloudflareaccess.com\",\"audience\":\"" +
                                                               std::string(64, 'b') + "\"}}");
    LAPILLI_CHECK_EQ(site.ask("POST", "/api/v1/cf-access/apps/remove", R"({"hostname":"app.example.com","service":"web"})").status, 200);
    LAPILLI_CHECK_EQ(json::stringify(site.runtime["web"]), std::string("{\"other\":1}"));
}

LAPILLI_TEST("an application is neither made nor removed for a service that can have no settings") {
    const Json fixture = json::parse(test::fixture("cloudflare.json"));
    Site site;
    site.answers = fixture["base"];
    site.runtime_refusal = "service code must contain lowercase letters, digits, and hyphens only";
    const auto changed = [&site] {
        return std::any_of(site.calls.begin(), site.calls.end(), [](const Json& call) { return !call["call"].get<std::string>().starts_with("GET "); });
    };
    LAPILLI_CHECK_EQ(site.ask("POST", "/api/v1/cf-access/apps", R"({"hostname":"app.example.com","name":"App","policy_id":"p1","service":"We b"})").status, 502);
    LAPILLI_CHECK(!changed());
    LAPILLI_CHECK_EQ(site.ask("POST", "/api/v1/cf-access/apps/remove", R"({"hostname":"app.example.com","service":"We b"})").status, 502);
    LAPILLI_CHECK(!changed());
}

LAPILLI_TEST("two changes are made one after the other") {
    const Json fixture = json::parse(test::fixture("cloudflare.json"));
    Site site;
    site.answers = fixture["base"];
    std::atomic<int> inside{0};
    std::atomic<bool> together{false};
    site.on_answer = [&] {
        if (++inside > 1) together = true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        --inside;
    };
    std::vector<std::thread> threads;
    for (int i = 0; i < 4; ++i) {
        threads.emplace_back([&site] { (void)site.ask("POST", "/api/v1/cf-tunnel/routes", R"({"hostname":"app.example.com","service":"http://127.0.0.1:1","path":"/a"})"); });
    }
    for (auto& thread : threads) thread.join();
    LAPILLI_CHECK(!together);
}

LAPILLI_TEST("a list that comes in pages is read to its end") {
    const Json fixture = json::parse(test::fixture("cloudflare.json"));
    Site site;
    const std::string list = "GET /accounts/" + std::string(32, 'a') + "/access/policies";
    const auto page = [](const char* id) {
        return Json{{"status", 200}, {"text", json::stringify(Json{{"success", true}, {"result", Json::array({Json{{"id", id}, {"name", id}, {"decision", "allow"}}})}, {"result_info", Json{{"page", 1}, {"total_pages", 2}}}})}};
    };
    site.answers = Json{{list, page("one")}, {list + "?page=2", page("two")}};
    const auto answer = site.ask("GET", "/api/v1/cf-access/policies", "");
    LAPILLI_CHECK_EQ(answer.status, 200);
    LAPILLI_CHECK_EQ(json::parse(answer.body)["policies"].size(), std::size_t{2});
    LAPILLI_CHECK_EQ(site.calls.size(), std::size_t{2});
}
