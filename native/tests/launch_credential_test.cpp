// Domain: secrets
// Stage 3c-2c: prepareSpawnEnv (process/cernere-launch-credential.ts). The Cernere base URL
// rules, the request body, the retries (429 / 5xx and network errors with the same launch id),
// the strict response check, and the child env (issuer variables removed, the three set).
#include "lapilli/test/check.hpp"

#include "process/launch_credential.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace pr = excubitor::process;
using lapilli::Json;
using lapilli::http::ClientRequest;
using lapilli::http::ClientResponse;

namespace {

constexpr const char* kLaunchId = "11111111-2222-4333-8444-555555555555";
constexpr const char* kAdmin = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee";

std::string throws_message(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "(no throw)";
}

Json service() {
    return lapilli::json::parse(R"({"code":"corpus","cernere_launch_credentials":{
        "issuer_client_id_env":"ISSUER_ID","issuer_client_secret_env":"ISSUER_SECRET","target_project":"corpus"}})");
}

pr::EnvList base_env(const std::string& url = "https://cernere.example") {
    return {{"CERNERE_BASE_URL", url}, {"ISSUER_ID", "issuer"}, {"ISSUER_SECRET", "issuer-secret"}, {"KEEP", "1"}};
}

Json good_body() {
    Json body = Json::object();
    body["targetProjectKey"] = "corpus";
    body["launchId"] = kLaunchId;
    body["clientId"] = "client-1";
    body["adminUserIds"] = Json::array({kAdmin});
    body["issuedAt"] = "2026-12-14T01:02:03.456Z";
    body["idempotent"] = false;
    return body;
}

ClientResponse respond(int status, const std::string& body) {
    ClientResponse response;
    response.status = status;
    response.body = body;
    return response;
}

pr::LaunchCredentialOptions options_with(std::function<ClientResponse(const ClientRequest&)> fetch) {
    pr::LaunchCredentialOptions options;
    options.fetch = std::move(fetch);
    options.launch_id = kLaunchId;
    options.target_client_secret = "target-secret";
    return options;
}

std::string env_value(const pr::EnvList& env, const std::string& key) { return pr::lookup_env(env, key).value_or("(none)"); }

} // namespace

LAPILLI_TEST("Cernere base URL: https, or http for loopback and Tailscale; no credentials, query or fragment") {
    LAPILLI_CHECK_EQ(pr::normalize_cernere_base_url("https://cernere.example/"), std::string("https://cernere.example"));
    LAPILLI_CHECK_EQ(pr::normalize_cernere_base_url("http://127.0.0.1:3000"), std::string("http://127.0.0.1:3000"));
    LAPILLI_CHECK_EQ(pr::normalize_cernere_base_url("http://100.84.227.24:3000/"), std::string("http://100.84.227.24:3000"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::normalize_cernere_base_url("http://cernere.example"); }),
                     std::string("CERNERE_BASE_URL must use HTTPS except for loopback or Tailscale (100.64.0.0/10)"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::normalize_cernere_base_url("https://u:p@cernere.example"); }),
                     std::string("CERNERE_BASE_URL must not contain credentials, query, or fragment"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::normalize_cernere_base_url("https://cernere.example/?a=1"); }),
                     std::string("CERNERE_BASE_URL must not contain credentials, query, or fragment"));
    LAPILLI_CHECK_EQ(throws_message([] { pr::normalize_cernere_base_url("not a url"); }),
                     std::string("CERNERE_BASE_URL must be a valid absolute URL"));
    LAPILLI_CHECK(pr::is_tailscale_ipv4("100.64.0.1"));
    LAPILLI_CHECK(pr::is_tailscale_ipv4("100.127.255.255"));
    LAPILLI_CHECK(!pr::is_tailscale_ipv4("100.128.0.1"));
    LAPILLI_CHECK(!pr::is_tailscale_ipv4("100.64.0"));
    LAPILLI_CHECK(!pr::is_tailscale_ipv4("100.64.0.256"));
}

LAPILLI_TEST("launch credential: the request, and the child env without the issuer variables") {
    std::vector<ClientRequest> seen;
    const auto env = pr::prepare_spawn_env(service(), base_env(), options_with([&](const ClientRequest& request) {
        seen.push_back(request);
        return respond(200, lapilli::json::stringify(good_body()));
    }));
    LAPILLI_CHECK_EQ(seen.size(), std::size_t(1));
    LAPILLI_CHECK_EQ(seen[0].method, std::string("POST"));
    LAPILLI_CHECK_EQ(seen[0].url, std::string("https://cernere.example/api/auth/project-launch-credential"));
    LAPILLI_CHECK_EQ(seen[0].body,
                     std::string(R"({"client_id":"issuer","client_secret":"issuer-secret","target_project_key":"corpus",)"
                                 R"("launch_id":"11111111-2222-4333-8444-555555555555","target_client_secret":"target-secret"})"));
    LAPILLI_CHECK_EQ(env_value(env, "ISSUER_ID"), std::string("(none)"));
    LAPILLI_CHECK_EQ(env_value(env, "ISSUER_SECRET"), std::string("(none)"));
    LAPILLI_CHECK_EQ(env_value(env, "KEEP"), std::string("1"));
    LAPILLI_CHECK_EQ(env_value(env, "CERNERE_PROJECT_CLIENT_ID"), std::string("client-1"));
    LAPILLI_CHECK_EQ(env_value(env, "CERNERE_PROJECT_CLIENT_SECRET"), std::string("target-secret"));
    LAPILLI_CHECK_EQ(env_value(env, "CORPUS_ADMIN_IDS"), std::string(kAdmin));

    // No cernere_launch_credentials: the env is unchanged and nothing is fetched.
    const auto plain = pr::prepare_spawn_env(lapilli::json::parse(R"({"code":"svc"})"), base_env(), {});
    LAPILLI_CHECK(plain == base_env());
}

LAPILLI_TEST("launch credential: retries 429 / 5xx and network errors, not 4xx") {
    int calls = 0;
    const auto env = pr::prepare_spawn_env(service(), base_env(), options_with([&](const ClientRequest&) -> ClientResponse {
        ++calls;
        if (calls == 1) return respond(503, "");
        if (calls == 2) throw std::runtime_error("connect");
        return respond(200, lapilli::json::stringify(good_body()));
    }));
    LAPILLI_CHECK_EQ(calls, 3);
    LAPILLI_CHECK_EQ(env_value(env, "CERNERE_PROJECT_CLIENT_ID"), std::string("client-1"));

    calls = 0;
    LAPILLI_CHECK_EQ(throws_message([&] {
                         pr::prepare_spawn_env(service(), base_env(), options_with([&](const ClientRequest&) {
                             ++calls;
                             return respond(403, "");
                         }));
                     }),
                     std::string("Cernere launch credential issuance failed for corpus: HTTP 403"));
    LAPILLI_CHECK_EQ(calls, 1);

    calls = 0;
    LAPILLI_CHECK_EQ(throws_message([&] {
                         pr::prepare_spawn_env(service(), base_env(), options_with([&](const ClientRequest&) {
                             ++calls;
                             return respond(429, "");
                         }));
                     }),
                     std::string("Cernere launch credential issuance failed for corpus: HTTP 429"));
    LAPILLI_CHECK_EQ(calls, 3);

    LAPILLI_CHECK_EQ(throws_message([&] {
                         pr::prepare_spawn_env(service(), base_env(), options_with([&](const ClientRequest&) -> ClientResponse {
                             throw std::runtime_error("timeout");
                         }));
                     }),
                     std::string("Cernere launch credential issuance failed for corpus: network or timeout error"));
}

LAPILLI_TEST("launch credential: missing env and invalid responses") {
    pr::EnvList missing = base_env();
    missing.erase(missing.begin() + 2);
    LAPILLI_CHECK_EQ(throws_message([&] { pr::prepare_spawn_env(service(), missing, options_with({})); }),
                     std::string("service launch credential issuance requires env ISSUER_SECRET"));
    LAPILLI_CHECK_EQ(throws_message([&] { pr::prepare_spawn_env(service(), base_env("http://cernere.example"), options_with({})); }),
                     std::string("CERNERE_BASE_URL must use HTTPS except for loopback or Tailscale (100.64.0.0/10)"));

    const auto invalid_with = [&](const std::function<void(Json&)>& change) {
        Json body = good_body();
        change(body);
        const std::string text = lapilli::json::stringify(body);
        return throws_message([&] {
            pr::prepare_spawn_env(service(), base_env(), options_with([&](const ClientRequest&) { return respond(200, text); }));
        });
    };
    const std::string invalid = "Cernere launch credential response is invalid for corpus";
    LAPILLI_CHECK_EQ(invalid_with([](Json& body) { body["extra"] = 1; }), invalid);
    LAPILLI_CHECK_EQ(invalid_with([](Json& body) { body.erase("idempotent"); }), invalid);
    LAPILLI_CHECK_EQ(invalid_with([](Json& body) { body["launchId"] = "aaaaaaaa-bbbb-4ccc-8ddd-eeeeeeeeeeee"; }), invalid);
    LAPILLI_CHECK_EQ(invalid_with([](Json& body) { body["targetProjectKey"] = "other"; }), invalid);
    LAPILLI_CHECK_EQ(invalid_with([](Json& body) { body["adminUserIds"] = Json::array(); }), invalid);
    LAPILLI_CHECK_EQ(invalid_with([](Json& body) { body["adminUserIds"] = Json::array({"not-a-uuid"}); }), invalid);
    LAPILLI_CHECK_EQ(invalid_with([](Json& body) { body["issuedAt"] = "2026-02-30T00:00:00Z"; }), invalid);
    LAPILLI_CHECK_EQ(invalid_with([](Json& body) { body["clientId"] = ""; }), invalid);
    LAPILLI_CHECK_EQ(throws_message([&] {
                         pr::prepare_spawn_env(service(), base_env(), options_with([](const ClientRequest&) { return respond(200, "{"); }));
                     }),
                     invalid);
}
