// Domain: secrets
// Stage 5f: the Vault written from C++ and its routes (src/vault/vault.test.ts, project-vaults.test.ts,
// src/secrets/secret-agent*.test.ts).
#include "backend/vault_routes.hpp"
#include "secrets/service_agent_token.hpp"
#include "support/test_support.hpp"
#include "vault/vault_doc.hpp"
#include "vault/vault_inject.hpp"

#include <lapilli/test/check.hpp>

using namespace excubitor;
using lapilli::Json;
namespace be = excubitor::backend;

namespace {

constexpr long long kNow = 1767312010000;

struct Fixture {
    test::TempDir dir;
    vault::SharedVault vault{dir.file("vault")};
    std::vector<std::string> logs;
    be::ApiRouter router{be::ApiRouterOptions{{}, {}, [](int, const std::string&, const Json&) {}, [] { return std::string("id"); }, [] { return 0LL; }}};

    Fixture() {
        be::VaultRoutesDeps deps;
        deps.vault = &vault;
        deps.resolve = [this](const std::string& service) {
            vault::PeerSource source;
            source.fetch = [](const std::string& peer, const std::string& code) {
                return vault::PeerReply{vault::Verdict::approved, Json{{"env", {{"A", code + ", from " + peer}}}}};
            };
#ifndef __linux__
            source.elsewhere = [](const std::string& peer, const std::string& code, bool) { return Json{{"A", code + ", from " + peer}}; };
#endif
            source.notice = [](const char*, const std::string&, std::int64_t) {};
            vault::Vault own(dir.file("vault"));
            return vault::resolve_vault_env(service, own, &source);
        };
        deps.peer_exists = [](const std::string& id) { return id == "head-office"; };
        deps.master_secret = [] { return std::string("master"); };
        deps.legacy_token = "shared-token";
        deps.now_ms = [] { return kNow; };
        deps.log = [this](const std::string&, int, const std::string& message, const Json& fields) {
            logs.push_back(message + " " + lapilli::json::stringify(fields));
        };
        be::add_vault_routes(router, deps);
    }
    std::optional<be::LocalResponse> raw(const std::string& method, const std::string& target, const Json& body, const be::HeaderList& headers) {
        be::HttpRequest request;
        request.method = method;
        request.target = target;
        request.path = target.substr(0, target.find('?'));
        if (target.find('?') != std::string::npos) request.query = target.substr(target.find('?') + 1);
        request.headers = {{"Host", "127.0.0.1:17332"}, {"Content-Type", "application/json"}};
        request.headers.insert(request.headers.end(), headers.begin(), headers.end());
        request.body = lapilli::json::stringify(body);
        return router.handle(request);
    }
    /** "status body" */
    std::string call(const std::string& method, const std::string& target, const Json& body = Json::object(), const be::HeaderList& headers = {}) {
        const auto response = raw(method, target, body, headers);
        return response ? std::to_string(response->status) + " " + response->body : "relayed";
    }
    std::string resolve(const Json& body, const std::string& token) {
        return call("POST", "/api/v1/secrets/resolve", body, {{"Authorization", "Bearer " + token}});
    }
};

const std::string kDone = R"(200 {"ok":true})";
const std::string kInvalid = R"(400 {"error":"invalid_body"})";

} // namespace

LAPILLI_TEST("a secret goes in, is bound and never comes out") {
    Fixture test;
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/entries/DB_PASSWORD", Json{{"value", "hidden-value"}}), kDone);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/bindings/demo", Json{{"names", {"NOT_SET", "DB_PASSWORD", "DB_PASSWORD"}}}), kDone);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/overrides/demo", Json{{"names", Json::array({"DB_PASSWORD"})}}), kDone);
    const std::string kind = test.call("GET", "/api/v1/vault").find(R"("keystore":"dpapi")") == std::string::npos ? "file" : "dpapi";
    LAPILLI_CHECK_EQ(test.call("GET", "/api/v1/vault"),
                     R"(200 {"keystore":")" + kind +
                         R"(","source_peer_id":null,"entries":[{"name":"DB_PASSWORD","updated_at":1767312010000,"used_by":["demo"],"visibility":"secret"}],)"
                         R"("bindings":{"demo":[{"name":"DB_PASSWORD","present":true},{"name":"NOT_SET","present":false}]},)"
                         R"("overrides":{"demo":[{"name":"DB_PASSWORD","present":true}]},"cached_services":[],"projects":[]})");
    const std::string file = lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(test.dir.file("vault/vault.json")), 1 << 20);
    LAPILLI_CHECK(file.find("hidden-value") == std::string::npos);
    LAPILLI_CHECK(file.starts_with("{\n  \"version\": 1,\n  \"entries\": {\n    \"DB_PASSWORD\": {\n      \"sealed\": {"));
    for (const auto& line : test.logs) LAPILLI_CHECK(line.find("hidden-value") == std::string::npos);
    // A Vault opened anew reads the same value with the stored key.
    LAPILLI_CHECK_EQ(vault::Vault(test.dir.file("vault")).env_for("demo")->env["DB_PASSWORD"], Json("hidden-value"));
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/bindings/demo", Json{{"names", Json::array()}}), kDone);
    LAPILLI_CHECK(!vault::Vault(test.dir.file("vault")).env_for("demo"));
    LAPILLI_CHECK_EQ(test.call("DELETE", "/api/v1/vault/entries/DB_PASSWORD"), kDone);
    LAPILLI_CHECK_EQ(test.call("DELETE", "/api/v1/vault/entries/DB_PASSWORD"), std::string(R"(404 {"error":"not_found"})"));
}

LAPILLI_TEST("shared and secret entries do not replace each other") {
    Fixture test;
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/shared/REGION", Json{{"value", "tokyo"}}), kDone);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/entries/TOKEN", Json{{"value", "t"}}), kDone);
    LAPILLI_CHECK_EQ(test.call("GET", "/api/v1/vault/shared"), std::string(R"(200 {"entries":[{"name":"REGION","value":"tokyo","updated_at":1767312010000}]})"));
    LAPILLI_CHECK_EQ(test.call("GET", "/api/v1/vault/shared/REGION"), std::string(R"(200 {"name":"REGION","value":"tokyo","updated_at":1767312010000})"));
    LAPILLI_CHECK_EQ(test.call("GET", "/api/v1/vault/shared/TOKEN"), std::string(R"(404 {"error":"not_found"})"));
    LAPILLI_CHECK(test.call("PUT", "/api/v1/vault/shared/TOKEN", Json{{"value", "x"}}).starts_with(R"(409 {"error":"secret_entry_exists")"));
    LAPILLI_CHECK(test.call("PUT", "/api/v1/vault/entries/REGION", Json{{"value", "x"}}).starts_with(R"(409 {"error":"shared_entry_exists")"));
    LAPILLI_CHECK_EQ(test.call("DELETE", "/api/v1/vault/shared/TOKEN"), std::string(R"(404 {"error":"not_found"})"));
    LAPILLI_CHECK_EQ(test.call("DELETE", "/api/v1/vault/shared/REGION"), kDone);
}

LAPILLI_TEST("only Excubitor's own page changes the class of an entry") {
    Fixture test;
    const std::string path = "/api/v1/vault/entries/TOKEN/visibility";
    const Json shared{{"visibility", "shared"}};
    const be::HeaderList own{{"Origin", "http://127.0.0.1:17332"}, {"Sec-Fetch-Site", "same-origin"}};
    test.call("PUT", "/api/v1/vault/entries/TOKEN", Json{{"value", "t"}});
    LAPILLI_CHECK_EQ(test.call("PUT", path, shared), std::string(R"(403 {"error":"local_origin_required"})"));
    LAPILLI_CHECK_EQ(test.call("PUT", path, shared, {{"Origin", "http://127.0.0.1:9999"}}).substr(0, 3), std::string("403"));
    LAPILLI_CHECK_EQ(test.call("PUT", path, Json{{"visibility", "public"}}, own), kInvalid);
    LAPILLI_CHECK_EQ(test.call("PUT", path, shared, own), kDone);
    LAPILLI_CHECK_EQ(test.call("PUT", path, shared, own), kDone);
    LAPILLI_CHECK_EQ(test.logs.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/entries/NONE/visibility", shared, own), std::string(R"(404 {"error":"not_found"})"));
    const auto allows = [](const std::string& origin, const std::string& host, const std::set<std::string>& listed) {
        be::HttpRequest request;
        request.headers = {{"Host", host}, {"Origin", origin}};
        security::BrowserAllowlist allowlist;
        allowlist.origins = listed;
        return be::allows_visibility_change(request, allowlist);
    };
    LAPILLI_CHECK(!allows("https://ex.example.test", "ex.example.test", {}));
    LAPILLI_CHECK(allows("https://ex.example.test", "ex.example.test", {"https://ex.example.test"}));
    LAPILLI_CHECK(!allows("null", "ex.example.test", {}));
}

LAPILLI_TEST("what a request may not say") {
    Fixture test;
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/entries/A", Json{{"value", 1}}), kInvalid);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/entries/A", Json{{"value", "x"}, {"more", 1}}), kInvalid);
    LAPILLI_CHECK(test.call("PUT", "/api/v1/vault/entries/9A", Json{{"value", "x"}}).starts_with(R"(400 {"error":"invalid_name")"));
    LAPILLI_CHECK(test.call("PUT", "/api/v1/vault/entries/__proto__", Json{{"value", "x"}}).starts_with(R"(400 {"error":"invalid_name")"));
    LAPILLI_CHECK(test.call("PUT", "/api/v1/vault/entries/A", Json{{"value", std::string(65537, 'x')}}).starts_with(R"(400 {"error":"invalid_value")"));
    LAPILLI_CHECK(test.call("PUT", "/api/v1/vault/bindings/_demo", Json{{"names", Json::array({"A"})}}).starts_with(R"(400 {"error":"invalid_service")"));
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/bindings/demo", Json{{"names", std::vector<std::string>(257, "A")}}), kInvalid);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/source", Json::object()), kInvalid);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/source", Json{{"peer_id", "nobody"}}), std::string(R"(400 {"error":"unknown_peer"})"));
    LAPILLI_CHECK(!std::filesystem::exists(test.dir.file("vault")));
}

LAPILLI_TEST("a project has a Vault of its own; a service uses one at most") {
    Fixture test;
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/projects/p1", Json{{"name", " One "}}), kDone);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/projects/p2", Json{{"name", "Two"}}), kDone);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/projects/%20", Json{{"name", "x"}}), kInvalid);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/entries/KEY?project=p1", Json{{"value", "own"}}), kDone);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/entries/KEY", Json{{"value", "common"}}), kDone);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/bindings/demo?project=p1", Json{{"names", Json::array({"KEY"})}}), kDone);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/bindings/demo", Json{{"names", Json::array({"KEY"})}}), kDone);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/bindings/demo?project=p2", Json{{"names", Json::array({"KEY"})}}),
                     std::string(R"(400 {"error":"invalid_project","message":"service is already bound to another project Vault"})"));
    LAPILLI_CHECK_EQ(test.call("GET", "/api/v1/vault/shared?project=none"), std::string(R"(400 {"error":"invalid_project","message":"unknown project Vault"})"));
    LAPILLI_CHECK_EQ(vault::Vault(test.dir.file("vault")).env_for("demo")->env["KEY"], Json("own"));
    const Json status = lapilli::json::parse(test.call("GET", "/api/v1/vault").substr(4));
    LAPILLI_CHECK_EQ(status["projects"][0]["name"], Json("One"));
    LAPILLI_CHECK_EQ(status["projects"][0]["entries"].size(), std::size_t{1});
    LAPILLI_CHECK_EQ(status["projects"][1]["bindings"], Json::object());
}

LAPILLI_TEST("a change made by another process meanwhile is not lost") {
    test::TempDir dir;
    const std::string path = dir.file("vault.json");
    int rounds = 0;
    vault::update_vault(path, [&](vault::VaultDoc& doc) {
        if (++rounds == 1) dir.write("vault.json", R"({"version":1,"bindings":{"other":["A"]}})");
        doc.bindings["mine"] = Json::array({"B"});
        return true;
    });
    LAPILLI_CHECK_EQ(rounds, 2);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(vault::read_vault(path).bindings), std::string(R"({"other":["A"],"mine":["B"]})"));
    // What only the supervisor's settings know stays too.
    dir.write("vault.json", R"({"version":1,"public_settings":{"demo":{"PORT":"1"}}})");
    vault::update_vault(path, [](vault::VaultDoc& doc) {
        doc.bindings["mine"] = Json::array({"B"});
        return true;
    });
    const std::string kept = lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(path), 1 << 20);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(lapilli::json::parse(kept)["public_settings"]), std::string(R"({"demo":{"PORT":"1"}})"));
}

LAPILLI_TEST("the secret-agent gives a service its own values only") {
    Fixture test;
    const std::string token = secrets::service_agent_token("demo", "master");
    test.call("PUT", "/api/v1/vault/entries/A", Json{{"value", "1"}});
    test.call("PUT", "/api/v1/vault/entries/B", Json{{"value", "2"}});
    test.call("PUT", "/api/v1/vault/bindings/demo", Json{{"names", {"A", "B"}}});
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "demo"}}, token),
                     std::string(R"(200 {"secrets":{"A":"1","B":"2"},"project_id":null,"environment":null,"source":"vault"})"));
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "demo"}, {"keys", Json::array({"B"})}}, token),
                     std::string(R"(200 {"secrets":{"B":"2"},"project_id":null,"environment":null,"source":"vault"})"));
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "demo"}, {"keys", {"B", "C"}}}, token),
                     std::string(R"(403 {"error":"keys_not_bound","message":"requested keys are not bound to this service"})"));
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "other"}}, token), std::string(R"(403 {"error":"service_mismatch"})"));
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "demo"}}, "wrong"), std::string(R"(401 {"error":"unauthorized"})"));
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "demo"}}, "exsa1.demo.wrong"), std::string(R"(401 {"error":"unauthorized"})"));
    LAPILLI_CHECK_EQ(test.resolve(nullptr, token), std::string(R"(400 {"error":"invalid_body","detail":{"formErrors":["Expected object, received null"],"fieldErrors":{}}})"));
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "other"}}, "shared-token"),
                     std::string(R"(404 {"error":"no_mapping","message":"service has no resolved Vault binding"})"));
    test.call("DELETE", "/api/v1/vault/entries/A");
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "demo"}}, token), std::string(R"(502 {"error":"fetch_failed","message":"service Vault resolution failed"})"));
    // On a site PC the head office is asked for a service that has no values here.
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/source", Json{{"peer_id", "head-office"}}), kDone);
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "demo"}}, token).substr(0, 3), std::string("502"));
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "other"}}, "shared-token"),
                     std::string(R"(200 {"secrets":{"A":"other, from head-office"},"project_id":null,"environment":null,"source":"vault"})"));
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/vault/source", Json{{"peer_id", nullptr}}), kDone);
    LAPILLI_CHECK_EQ(test.resolve(Json{{"service", "demo"}}, token).substr(0, 3), std::string("502"));
}
