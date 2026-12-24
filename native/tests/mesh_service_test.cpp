// Domain: federation
// Stage 5g: the door for other nodes, this node's health answer, the rounds over the peers, the alerts and the
// screens' routes (src/federation/*.test.ts, src/overview/model.test.ts).
#include "backend/federation_routes.hpp"
#include "federation/alerts.hpp"
#include "federation/mesh_listener.hpp"
#include "federation/mesh_service.hpp"
#include "federation/mesh_view.hpp"
#include "overview/overview.hpp"
#include "support/mesh_fixture.hpp"

#include <lapilli/test/check.hpp>

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>

#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>

using namespace excubitor;
using namespace excubitor::federation;
namespace be = excubitor::backend;
namespace http = lapilli::http;

namespace {

Json catalog_json() {
    return lapilli::json::parse(R"({"services":[
        {"code":"web","name":"Web","command":"x","project_code":"site","repo":"LUDIARS/Web","runtime":"node","autostart":true},
        {"code":"db","name":"Database","runtime":"docker","repo":"other/Db"},
        {"code":"off","name":"Off","disabled":true},
        {"code":"excubitor","name":"Excubitor","runtime":"node","ports":[{"port":17332},{"port":17335,"role":"federation"}]}],
        "federation":{"peer_timeout_ms":100,"stale_after_sec":10}})");
}

struct ServiceFixture : test::MeshFixture {
    be::CatalogState catalog;
    std::unique_ptr<vault::SharedVault> vault;
    std::unique_ptr<MeshNode> node;
    std::unique_ptr<MeshService> service;
    std::shared_ptr<monitor::HealthRound> round = std::make_shared<monitor::HealthRound>();
    std::vector<std::string> told;
    /** What Cernere answers an introspection with; 0 = no answer. */
    int authority_status = 200;
    /** Who asked for what: "peer grant POST /path". */
    std::vector<std::string> operations;
    be::ApiRouter router{be::ApiRouterOptions{{}, {}, [](int, const std::string&, const Json&) {}, [] { return std::string("id"); }, [] { return 0LL; }}};

    ServiceFixture() {
        env.set("EXCUBITOR_MESH_TOKEN", "own-token");
        catalog.set(catalog_json());
        database->with([](db::Database& db) {
            db.exec("INSERT INTO services (id, code, name, is_active, catalog_snapshot) VALUES ('s1','web','Web',1,'{}'),('s2','db','Database',1,'{}'),('s3','excubitor','Excubitor',1,'{}');"
                    "INSERT INTO service_instances (id, service_id, state, port, git_branch) VALUES ('i1','s1','running',3000,'main'),('i2','s2','stopped',NULL,NULL);"
                    "INSERT INTO federation_operations (id, requested_by, target_kind, target_code, action, source, status, steps, created_at)"
                    " VALUES ('o1','b/excubitor','service','web','restart','origin','succeeded','[{\"step\":\"restart\",\"ok\":true,\"detail\":\"\"}]',5)");
            return 0;
        });
        round->started_at = 1000;
        round->completed_at = 3000;
        round->interval_ms = 60000;
        round->results["web"] = {true, "http", std::nullopt, "1.2.3"};
        round->results["db"] = {false, "not_configured", std::nullopt, std::nullopt};
        vault = std::make_unique<vault::SharedVault>(dir.file("vault"));
        const auto quiet = [](const std::string&, int, const std::string&, const Json&) {};
        node = std::make_unique<MeshNode>(env, *database, quiet, [this](const http::ClientRequest& request) {
            if (request.url == "https://cr.test/token") return answer(200, R"({"access_token":"cr-token"})");
            if (request.url == "https://cr.test/introspect" && authority_status == 0) throw http::FetchError(http::FetchErrorKind::timeout, "timeout");
            if (request.url == "https://cr.test/introspect" && authority_status != 200) return answer(authority_status, "{}");
            if (request.url == "https://cr.test/introspect") return answer(200, lapilli::json::stringify(Json{{"active", true}, {"claims", claims}}));
            return peer(request);
        });
        MeshServiceOptions options;
        options.env = &env;
        options.node = node.get();
        options.database = database.get();
        options.catalog = &catalog;
        options.vault = vault.get();
        options.self.node = "本社";
        options.self.platform = platform_info("host", "v22");
        options.self.git_branch = "main";
        options.version = [] { return std::string("9.9.9"); };
        options.health = [this] { return round; };
        options.alerts = [] { return Json::array(); };
        options.listener = [] { return ListenerStatus{true, {"127.0.0.1:1"}, std::nullopt}; };
        options.discord = [] {
            daily::DiscordConfig config;
            config.webhook_url = "https://discord.test";
            config.peer_alerts = true;
            return std::optional(config);
        };
        options.send = [this](const std::string&, const std::string& text) { told.push_back(text); };
        options.operations = [this](const Caller& caller, const be::LocalRequest& asked) {
            const std::string grant = caller.grants.empty() ? "none" : caller.grants.front().action;
            operations.push_back(caller.peer_id + " " + grant + " " + asked.method + " " + asked.path + (caller.reauthorize ? "" : " for good"));
            return std::optional(be::LocalResponse{});
        };
        options.colab = [this](const Caller& caller, const be::LocalRequest& request) {
            operations.push_back(caller.peer_id + " colab " + request.method + " " + request.path);
            return std::optional(be::json_response(Json{{"error", "colab_job_missing"}}, 404));
        };
        options.now_ms = [this] { return now; };
        options.log = quiet;
        service = std::make_unique<MeshService>(std::move(options));
        be::add_federation_routes(router, {&env, service.get(), &node->peers(), database.get(), &catalog, "本社",
                                           [] { return ListenerStatus{true, {"127.0.0.1:1"}, std::nullopt}; }, [] { return std::string("new-id"); },
                                           [this] { return now; }, [](int, const std::string&, const Json&) {}});
    }

    static be::LocalRequest request(const std::string& method, const std::string& target, const std::string& body = {}, http::Headers headers = {}) {
        be::LocalRequest out;
        out.method = method;
        out.target = target;
        out.path = target.substr(0, target.find('?'));
        out.headers = {{"Host", "127.0.0.1:17332"}, {"Content-Type", "application/json"}};
        out.headers.insert(out.headers.end(), headers.begin(), headers.end());
        out.body = body;
        return out;
    }
    SignedRequest parts(const std::string& method, const std::string& path, const std::string& body = {}) const { return {method, path, now, new_nonce(), body}; }
    /** As "b/excubitor" signs it. */
    be::LocalRequest proven(const std::string& method, const std::string& path, const std::string& body = {}) const {
        auto out = request(method, path, body, proof_headers(test::mesh_private_key(), "b/excubitor", "a/excubitor", "cr-token", parts(method, path, body)));
        out.https = true;
        return out;
    }
    /** As a peer with the shared token signs it; the header's token is this node's, the signature's the peer's own. */
    be::LocalRequest shared(const std::string& method, const std::string& path, const std::string& peer_token = "peer-token") const {
        auto headers = token_headers(peer_token, "b", parts(method, path));
        headers.emplace_back("authorization", "Bearer own-token");
        return request(method, path, {}, headers);
    }
    std::string ask(const be::LocalRequest& given) {
        const auto response = service->peer_route(given);
        if (!response) return "none";
        return std::to_string(response->status) + " " + response->body.substr(0, 60);
    }
    std::string call(const std::string& method, const std::string& target, const Json& body = Json::object()) {
        const auto response = router.handle(request(method, target, lapilli::json::stringify(body)));
        return response ? std::to_string(response->status) + " " + response->body : "relayed";
    }
    void use_cr() { write_policy(R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor"}})"); }
};

Json grant(const std::string& action, const std::string& resource, const Json& keys = nullptr) {
    Json out{{"action", action}, {"resource", resource}};
    if (!keys.is_null()) out["keys"] = keys;
    return out;
}

AlertObservation seen(const std::string& status, std::optional<std::string> error = std::nullopt, Json alerts = nullptr) {
    return {"mac", "kaoimac", status, std::move(error), std::move(alerts)};
}

Json disk(const char* level) { return Json{{"key", "disk:/"}, {"kind", "disk"}, {"level", level}, {"message", "ストレージ残り"}}; }

/** A self-signed certificate for 127.0.0.1, made here. */
void write_certificate(const test::TempDir& dir) {
    EVP_PKEY* key = EVP_EC_gen("P-256");
    X509* certificate = X509_new();
    ASN1_INTEGER_set(X509_get_serialNumber(certificate), 1);
    X509_gmtime_adj(X509_getm_notBefore(certificate), -3600);
    X509_gmtime_adj(X509_getm_notAfter(certificate), 3600);
    X509_set_pubkey(certificate, key);
    // A name of its own: OpenSSL 4 gives the certificate's one out for reading only.
    X509_NAME* name = X509_NAME_new();
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): OpenSSL takes bytes as unsigned char* (§C2.5)
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC, reinterpret_cast<const unsigned char*>("mesh"), -1, -1, 0);
    X509_set_subject_name(certificate, name);
    X509_set_issuer_name(certificate, name);
    X509_NAME_free(name);
    X509_sign(certificate, key, EVP_sha256());
    const auto text_of = [](auto&& write) {
        BIO* bio = BIO_new(BIO_s_mem());
        write(bio);
        char* data = nullptr;
        const long size = BIO_get_mem_data(bio, &data);
        std::string text(data, static_cast<std::size_t>(size));
        BIO_free(bio);
        return text;
    };
    dir.write("cert.pem", text_of([&](BIO* bio) { PEM_write_bio_X509(bio, certificate); }));
    dir.write("key.pem", text_of([&](BIO* bio) { PEM_write_bio_PrivateKey(bio, key, nullptr, nullptr, 0, nullptr, nullptr); }));
    X509_free(certificate);
    EVP_PKEY_free(key);
}

/** "status body" of a POST; the certificate made above has no authority to check it with. */
std::string ask_tls(std::uint16_t port, const std::string& path, const std::string& body) {
    namespace asio = boost::asio;
    asio::io_context io;
    asio::ssl::context context(asio::ssl::context::tls_client);
    asio::ssl::stream<asio::ip::tcp::socket> stream(io, context);
    stream.lowest_layer().connect({asio::ip::make_address("127.0.0.1"), port});
    stream.handshake(asio::ssl::stream_base::client);
    asio::write(stream, asio::buffer("POST " + path + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body));
    std::string answer;
    boost::system::error_code ec;
    asio::read(stream, asio::dynamic_buffer(answer), ec);
    return answer.substr(9, 3) + " " + answer.substr(answer.find("\r\n\r\n") + 4);
}

} // namespace

LAPILLI_TEST("the shared token opens monitoring only, once a request, for a registered peer") {
    ServiceFixture mesh;
    LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("GET", "/api/v1/federation/node")), std::string(R"(503 {"error":"mesh_security_unavailable"})"));
    mesh.migrate();
    mesh.node->peers().create("p1", {"支社", "https://b.test", "peer-token", {}, {}, {}});
    const auto good = mesh.shared("GET", "/api/v1/federation/node");
    LAPILLI_CHECK_EQ(mesh.ask(good).substr(0, 4), std::string("200 "));
    LAPILLI_CHECK_EQ(mesh.ask(good), std::string(R"(401 {"error":"replayed_request"})"));
    LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("GET", "/api/v1/federation/node", "other")), std::string(R"(403 {"error":"peer_not_registered"})"));
    LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("POST", "/api/v1/federation/operations")), std::string(R"(403 {"error":"legacy_monitor_only"})"));
    LAPILLI_CHECK_EQ(mesh.ask(ServiceFixture::request("GET", "/api/v1/federation/node")), std::string(R"(401 {"error":"signature_required"})"));
    auto unknown = mesh.shared("GET", "/api/v1/federation/node");
    unknown.headers.back().second = "Bearer wrong";
    LAPILLI_CHECK_EQ(mesh.ask(unknown), std::string(R"(401 {"error":"unauthorized"})"));
    auto late = mesh.shared("GET", "/api/v1/federation/node");
    mesh.now += 6 * 60'000;
    LAPILLI_CHECK_EQ(mesh.ask(late), std::string(R"(401 {"error":"stale_request"})"));
    LAPILLI_CHECK_EQ(mesh.ask(ServiceFixture::request("GET", "/api/v1/federation/other")), std::string("none"));
}

LAPILLI_TEST("a workload proves itself with its own key, over HTTPS") {
    ServiceFixture mesh;
    mesh.use_cr();
    mesh.node->peers().create("p1", {"支社", "https://b.test", "peer-token", {}, {}, {}});
    mesh.claims = test::mesh_claims(Json::array({grant("monitor", "node:a/excubitor")}));
    const std::string path = "/api/v1/federation/node";
    const auto good = mesh.proven("GET", path);
    LAPILLI_CHECK_EQ(mesh.ask(good).substr(0, 4), std::string("200 "));
    LAPILLI_CHECK_EQ(mesh.ask(good), std::string(R"(401 {"error":"replayed_request"})"));
    auto plain = mesh.proven("GET", path);
    plain.https = false;
    LAPILLI_CHECK_EQ(mesh.ask(plain), std::string(R"(403 {"error":"mesh_https_required"})"));
    auto changed = mesh.proven("GET", path + "?a=1");
    changed.target = path + "?a=2";
    LAPILLI_CHECK_EQ(mesh.ask(changed), std::string(R"(401 {"error":"invalid_workload_proof"})"));
    auto late = mesh.proven("GET", path);
    mesh.now += 31'000;
    LAPILLI_CHECK_EQ(mesh.ask(late), std::string(R"(401 {"error":"stale_request"})"));
    mesh.now -= 31'000;
    // The shared token no longer opens anything for a peer that has moved on.
    LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("GET", path)), std::string(R"(403 {"error":"peer_not_registered"})"));
    mesh.claims = test::mesh_claims(Json::array());
    LAPILLI_CHECK_EQ(mesh.ask(mesh.proven("GET", path)), std::string(R"(403 {"error":"forbidden"})"));
    mesh.claims["exp"] = "2026-01-02T00:00:09.000Z";
    LAPILLI_CHECK_EQ(mesh.ask(mesh.proven("GET", path)), std::string(R"(401 {"error":"workload_authentication_failed"})"));
    // Cernere without a verdict is no revocation; its refusal is.
    mesh.claims = test::mesh_claims(Json::array({grant("monitor", "node:a/excubitor")}));
    for (const auto& [status, told] : std::vector<std::pair<int, std::string>>{{0, R"(503 {"error":"authority_unavailable"})"},
                                                                                {500, R"(503 {"error":"authority_unavailable"})"},
                                                                                {429, R"(503 {"error":"authority_unavailable"})"},
                                                                                {401, R"(401 {"error":"workload_authentication_failed"})"}}) {
        mesh.authority_status = status;
        LAPILLI_CHECK_EQ(mesh.ask(mesh.proven("GET", path)), told);
    }
    mesh.authority_status = 200;
    // A request goes on with the caller checked here, who can be asked about again; Colab's likewise, and only its own routes.
    mesh.claims = test::mesh_claims(Json::array({grant("operation:restart", "service:web")}));
    (void)mesh.ask(mesh.proven("POST", "/api/v1/federation/operations", R"({"a":1})"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(Json(mesh.operations)), std::string(R"(["p1 operation:restart POST /api/v1/federation/operations"])"));
    LAPILLI_CHECK_EQ(mesh.ask(mesh.proven("POST", "/api/v1/federation/colab/jobs/x/cancel", "{}")), std::string(R"(404 {"error":"colab_job_missing"})"));
    LAPILLI_CHECK_EQ(mesh.operations.back(), std::string("p1 colab POST /api/v1/federation/colab/jobs/x/cancel"));
    LAPILLI_CHECK(!mesh.service->peer_route(mesh.proven("GET", "/api/v1/federation/colab/jobs")));
    PeerPatch off;
    off.enabled = false;
    mesh.node->peers().update("p1", off);
    LAPILLI_CHECK_EQ(mesh.ask(mesh.proven("GET", path)), std::string(R"(403 {"error":"peer_not_registered"})"));
}

LAPILLI_TEST("a site gets the values its grant names, no more") {
    ServiceFixture mesh;
    mesh.use_cr();
    mesh.node->peers().create("p1", {"支社", "https://b.test", "peer-token", {}, {}, {}});
    mesh.vault->with([&mesh](vault::Vault& own) {
        for (const char* name : {"A", "B", "C"}) own.set_entry(name, std::string("value-") + name, "secret", mesh.now);
        own.set_bindings("web", {"A", "B", "C"});
    });
    const std::string path = "/api/v1/federation/vault/env";
    mesh.claims = test::mesh_claims(Json::array({grant("vault", "service:web", Json::array({"B", "A", "Z"}))}));
    const auto given = mesh.service->peer_route(mesh.proven("POST", path, R"({"service":"web"})"));
    LAPILLI_CHECK_EQ(given->body, std::string(R"({"env":{"A":"value-A","B":"value-B"},"missing":[],"visibility":{"A":"secret","B":"secret"}})"));
    LAPILLI_CHECK_EQ(mesh.ask(mesh.proven("POST", path, R"({"service":"db"})")), std::string(R"(403 {"error":"vault_grant_required"})"));
    LAPILLI_CHECK_EQ(mesh.ask(mesh.proven("POST", path, "[]")), std::string(R"(400 {"error":"invalid_body"})"));
    mesh.claims = test::mesh_claims(Json::array({grant("vault", "service:db", Json::array({"A"}))}));
    LAPILLI_CHECK_EQ(mesh.ask(mesh.proven("POST", path, R"({"service":"db"})")), std::string(R"(404 {"error":"not_bound"})"));
}

LAPILLI_TEST("this node's health answer holds the last round and is the contract its peers check") {
    ServiceFixture mesh;
    const Json payload = mesh.service->payload();
    const Json& web = payload["services"][2];
    LAPILLI_CHECK_EQ(payload["services"].size(), std::size_t{3});
    LAPILLI_CHECK_EQ(web["code"].get<std::string>(), std::string("web"));
    LAPILLI_CHECK_EQ(web["repository"].get<std::string>(), std::string("LUDIARS/Web"));
    LAPILLI_CHECK_EQ(web["kind"].get<std::string>(), std::string("managed"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(web["health"]),
                     std::string(R"({"state":"up","reason":"http","detail":null,"checked_at":3000,"reported_version":"1.2.3"})"));
    LAPILLI_CHECK(payload["services"][0]["repository"].is_null());
    LAPILLI_CHECK_EQ(payload["services"][0]["health"]["state"].get<std::string>(), std::string("unmonitored"));
    LAPILLI_CHECK_EQ(payload["services"][1]["health"]["state"].get<std::string>(), std::string("unknown"));
    LAPILLI_CHECK_EQ(payload["scan"]["duration_ms"].get<long long>(), 2000LL);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(payload["summary"]),
                     std::string(R"({"service":"excubitor","services_total":3,"up":1,"down":1,"unknown":1,"open_errors":0})"));
    LAPILLI_CHECK_EQ(payload["operations"][0]["last_step"].get<std::string>(), std::string("restart"));

    const PeerCallResult answer{true, 200, payload, std::nullopt};
    const auto outcome = classify_peer_response(answer, 12);
    LAPILLI_CHECK_EQ(outcome.error.value_or("none"), std::string("none"));
    // The same values; only the order of the keys is the contract's own.
    const auto sorted = [](const Json& value) { return nlohmann::json::parse(lapilli::json::stringify(value)).dump(); };
    LAPILLI_CHECK_EQ(sorted(*outcome.payload), sorted(payload));

    // Nothing is collected for a request: before the first copy there is none.
    mesh.migrate();
    mesh.node->peers().create("p1", {"支社", "https://b.test", "peer-token", {}, {}, {}});
    LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("GET", "/api/v1/federation/health")), std::string(R"(503 {"error":"snapshot_pending"})"));
    mesh.service->refresh_payload();
    LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("GET", "/api/v1/federation/health")).substr(0, 14), std::string(R"(200 {"schema":)"));
}

LAPILLI_TEST("a peer's answer is trusted no further than the contract") {
    const auto status = [](PeerCallResult result) { return classify_peer_response(result, 5).status; };
    LAPILLI_CHECK_EQ(status({false, std::nullopt, nullptr, "fetch failed"}), std::string("down"));
    LAPILLI_CHECK_EQ(status({false, std::nullopt, nullptr, "mesh_security_not_configured"}), std::string("unauthorized"));
    LAPILLI_CHECK_EQ(status({false, 403, Json{{"error", "peer_not_registered"}}, "x"}), std::string("unregistered"));
    LAPILLI_CHECK_EQ(status({false, 401, nullptr, "x"}), std::string("unauthorized"));
    LAPILLI_CHECK_EQ(status({false, 503, Json{{"error", "mesh_security_unavailable"}}, "x"}), std::string("unauthorized"));
    LAPILLI_CHECK_EQ(status({false, 503, Json{{"error", "authority_unavailable"}}, "x"}), std::string("unauthorized"));
    LAPILLI_CHECK_EQ(status({false, 502, nullptr, "x"}), std::string("down"));
    const auto old = classify_peer_response({true, 200, Json{{"schema", 1}}, std::nullopt}, 5);
    LAPILLI_CHECK_EQ(*old.error, std::string("incompatible health schema (peer=1, local=2) — 両拠点の Excubitor を同じ版へ更新してください"));
    const auto broken = classify_peer_response({true, 200, Json{{"schema", 2}, {"node", ""}}, std::nullopt}, 5);
    LAPILLI_CHECK(!broken.ok && broken.error->starts_with("invalid health payload (node"));
}

LAPILLI_TEST("a round asks every enabled peer and tells what it means") {
    ServiceFixture mesh;
    mesh.migrate();
    mesh.node->peers().create("p1", {"支社", "https://b.test", "peer-token", {}, {}, {}});
    PeerPatch off{"休止", "https://c.test", "t", {}, {}, false};
    mesh.node->peers().create("p2", off);
    Json theirs = mesh.service->payload();
    theirs["node"] = "site-b";
    theirs["alerts"] = Json::array({Json{{"key", "memory"}, {"kind", "memory"}, {"level", "warn"}, {"message", "メモリ 91%"}, {"value_pct", 91}, {"threshold_pct", 90}, {"since", 1}}});
    int asked = 0;
    mesh.peer = [&](const http::ClientRequest&) {
        ++asked;
        return test::MeshFixture::answer(200, lapilli::json::stringify(theirs));
    };
    mesh.service->poll_peers();
    LAPILLI_CHECK_EQ(asked, 1);
    LAPILLI_CHECK_EQ(mesh.told.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(mesh.told[0], std::string("⚠️ **拠点の資源アラート: site-b**\n- [warn] メモリ 91%"));
    LAPILLI_CHECK(mesh.node->peers().get("p1")->last_ok_at.has_value());

    mesh.peer = [](const http::ClientRequest&) { return test::MeshFixture::answer(500, "{}"); };
    mesh.now += 20'000;
    mesh.service->poll_peers();
    const auto state = mesh.service->peer_states()[0];
    LAPILLI_CHECK(state.status == "down" && state.payload && state.error == std::optional<std::string>("HTTP 500"));
    const Json view = lapilli::json::parse(mesh.call("GET", "/api/v1/federation/mesh").substr(4));
    LAPILLI_CHECK_EQ(view["nodes"].size(), std::size_t{2});
    LAPILLI_CHECK_EQ(view["nodes"][1]["node"].get<std::string>(), std::string("site-b"));
    LAPILLI_CHECK(view["nodes"][1]["stale"].get<bool>());
    LAPILLI_CHECK_EQ(lapilli::json::stringify(view["coverage"][2]["managed_by"]), std::string(R"(["本社","site-b"])"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(view["coverage"][2]["issues"]), std::string(R"(["duplicate_managed"])"));
    const Json older = lapilli::json::parse(mesh.call("GET", "/api/v1/federation/services").substr(4));
    LAPILLI_CHECK_EQ(older["peers"][0]["base_url"].get<std::string>(), std::string("https://b.test"));
    LAPILLI_CHECK(!older["peers"][0]["ok"].get<bool>());
    LAPILLI_CHECK_EQ(mesh.call("POST", "/api/v1/peers/p1/test"),
                     std::string(R"(200 {"ok":false,"status":500,"link":"down","latency_ms":0,"error":"HTTP 500","node":null})"));
}

LAPILLI_TEST("the alerts are told once, and again when Discord did not take them") {
    AlertNotifier notifier;
    std::vector<std::string> sent;
    int failures = 0;
    const auto send = [&](const std::string& text) {
        if (failures > 0) {
            --failures;
            throw std::runtime_error("delivery");
        }
        sent.push_back(text);
    };
    constexpr long long kDownAfter = 300'000;
    const auto round = [&](const AlertObservation& observation, long long now) {
        try {
            notifier.notify({observation}, now, kDownAfter, send);
            return true;
        } catch (const std::exception&) {
            return false;
        }
    };
    failures = 1;
    LAPILLI_CHECK(!round(seen("down", "mesh_security_not_configured"), 0));
    LAPILLI_CHECK(round(seen("down", "mesh_security_not_configured"), 1));
    LAPILLI_CHECK(round(seen("unauthorized", "x"), kDownAfter * 2));
    LAPILLI_CHECK_EQ(sent.size(), std::size_t{1});
    // Its end is no recovery, and a silence after it is counted afresh.
    LAPILLI_CHECK(round(seen("down", "timeout"), kDownAfter * 2));
    LAPILLI_CHECK_EQ(sent.size(), std::size_t{1});
    LAPILLI_CHECK(round(seen("down", "timeout"), kDownAfter * 3));
    LAPILLI_CHECK_EQ(sent.back(), std::string("🚨 **拠点が応答しません: kaoimac**\n5 分 応答なし (1970-01-01T00:10:00.000Z から)。\n状態: down — timeout"));
    LAPILLI_CHECK(round(seen("up", std::nullopt, Json::array({disk("warn")})), kDownAfter * 4 + 3'600'000));
    LAPILLI_CHECK_EQ(sent.size(), std::size_t{5});
    LAPILLI_CHECK_EQ(sent[2], std::string("✅ **拠点の監視を再開: kaoimac** (認証済みの応答を確認)"));
    LAPILLI_CHECK_EQ(sent[3], std::string("✅ **拠点が応答を再開: kaoimac** (応答なし 1 時間 10 分)"));
    LAPILLI_CHECK(round(seen("up", std::nullopt, Json::array({disk("warn")})), kDownAfter * 20));
    LAPILLI_CHECK_EQ(sent.size(), std::size_t{5});
    LAPILLI_CHECK(round(seen("up", std::nullopt, Json::array({disk("critical")})), kDownAfter * 21));
    LAPILLI_CHECK_EQ(sent.back(), std::string("⚠️ **拠点の資源アラート: kaoimac**\n- [critical] ストレージ残り"));
    LAPILLI_CHECK(round(seen("up", std::nullopt, Json::array()), kDownAfter * 22));
    LAPILLI_CHECK_EQ(sent.back(), std::string("✅ **資源アラート解消: kaoimac** (ストレージ /)"));
}

LAPILLI_TEST("the listener binds named addresses only and lets the private ranges in") {
    const auto entry = [](const std::string& text, std::optional<int> port = 17335) {
        const auto parsed = parse_listen_entry(text, port);
        const auto* address = std::get_if<ListenAddress>(&parsed);
        return address != nullptr ? address->host + " " + std::to_string(address->port) : std::get<std::string>(parsed);
    };
    LAPILLI_CHECK_EQ(entry("100.64.0.1"), std::string("100.64.0.1 17335"));
    LAPILLI_CHECK_EQ(entry("100.64.0.1:99"), std::string("100.64.0.1 99"));
    LAPILLI_CHECK_EQ(entry("fd7a:115c:a1e0::1"), std::string("fd7a:115c:a1e0::1 17335"));
    LAPILLI_CHECK_EQ(entry("[fd7a:115c:a1e0::1]:99"), std::string("fd7a:115c:a1e0::1 99"));
    LAPILLI_CHECK_EQ(entry("100.64.0.1:0"), std::string("invalid port in \"100.64.0.1:0\""));
    LAPILLI_CHECK(entry("0.0.0.0").starts_with("refusing wildcard bind"));
    LAPILLI_CHECK(entry("[::]:80").starts_with("refusing wildcard bind"));
    LAPILLI_CHECK(entry("100.64.0.1", std::nullopt).starts_with("no port for"));

    test::FakeEnv env;
    LAPILLI_CHECK(read_listen_config(env, 1).addresses.empty() && !read_listen_config(env, 1).error);
    env.set("EXCUBITOR_FEDERATION_LISTEN", "100.64.0.1, ::1");
    const auto config = read_listen_config(env, 17335);
    LAPILLI_CHECK_EQ(config.addresses.size(), std::size_t{2});
    for (const char* inside : {"100.64.0.1", "100.127.255.255", "::ffff:100.64.0.9", "127.0.0.1", "::1", "fd7a:115c:a1e0::5", "fd7a:115c:a1e0::5%eth0"}) {
        LAPILLI_CHECK(config.guard.allows(inside));
    }
    for (const char* outside : {"100.128.0.1", "192.168.0.2", "fd7a:115c:a1e1::5", "", "name"}) LAPILLI_CHECK(!config.guard.allows(outside));
    env.set("EXCUBITOR_FEDERATION_ALLOW_CIDRS", "10.0.0.0/33");
    LAPILLI_CHECK(read_listen_config(env, 1).error == std::optional<std::string>("EXCUBITOR_FEDERATION_ALLOW_CIDRS: invalid prefix in \"10.0.0.0/33\""));
    LAPILLI_CHECK_EQ(mesh_port_of(catalog_json()).value_or(0), 17335);
}

LAPILLI_TEST("the listener answers over TLS and refuses other sources") {
    ServiceFixture mesh;
    write_certificate(mesh.dir);
    mesh.env.set("EXCUBITOR_FEDERATION_LISTEN", "127.0.0.1:39411");
    mesh.env.set("EXCUBITOR_FEDERATION_TLS_CERT_FILE", mesh.dir.file("cert.pem"));
    const auto options = [&mesh] {
        MeshListenerOptions out;
        out.env = &mesh.env;
        out.handle = [](const be::LocalRequest& request) { return be::json_response(Json{{"https", request.https}, {"bytes", request.body.size()}}); };
        out.body_limit = [](const std::string& path) { return path == "/big" ? std::size_t{4096} : std::size_t{16}; };
        out.body_bytes = 4096;
        out.log = [](int, const std::string&, const Json&) {};
        return out;
    };
    // One file of the two is a mistake: nothing listens, and never in the clear.
    LAPILLI_CHECK(MeshListener(options()).status().error == std::optional<std::string>("invalid federation TLS configuration"));
    mesh.env.set("EXCUBITOR_FEDERATION_TLS_KEY_FILE", mesh.dir.file("key.pem"));
    MeshListener listener(options());
    listener.start();
    LAPILLI_CHECK(listener.status().tls);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(listener.status().json()), std::string(R"({"enabled":true,"listening":["127.0.0.1:39411"],"error":null})"));
    const auto ask = [](const std::string& path, std::size_t bytes) { return ask_tls(39411, path, std::string(bytes, 'x')); };
    LAPILLI_CHECK_EQ(ask("/small", 16), std::string(R"(200 {"https":true,"bytes":16})"));
    LAPILLI_CHECK_EQ(ask("/small", 17), std::string("413 Payload Too Large"));
    LAPILLI_CHECK_EQ(ask("/big", 4000), std::string(R"(200 {"https":true,"bytes":4000})"));
    listener.stop();
    test::FakeEnv clear({{"EXCUBITOR_FEDERATION_LISTEN", "127.0.0.1:39412"}});
    mesh.env.set("EXCUBITOR_FEDERATION_ALLOW_CIDRS", "10.0.0.0/8");
    LAPILLI_CHECK(!MeshListener([&] { auto out = options(); out.env = &clear; return out; }()).status().tls);
    MeshListener guarded(options());
    guarded.start();
    LAPILLI_CHECK_EQ(ask("/small", 1), std::string(R"(403 {"error":"forbidden"})"));
}

LAPILLI_TEST("the peers' routes check what they are given and never show a secret") {
    ServiceFixture mesh;
    LAPILLI_CHECK_EQ(mesh.call("POST", "/api/v1/peers", Json{{"name", ""}, {"base_url", "b"}}),
                     std::string(R"x(400 {"error":"invalid_body","detail":{"formErrors":[],"fieldErrors":{"name":["String must contain at least 1 character(s)"],"base_url":["Invalid url"],"token":["Required"]}}})x"));
    const std::string added = mesh.call("POST", "/api/v1/peers", Json{{"name", "支社"}, {"base_url", "https://b.test/"}, {"token", "peer-token-1234"}});
    LAPILLI_CHECK(added.starts_with(R"(201 {"ok":true,"peer":{"id":"new-id","name":"支社","base_url":"https://b.test","token_hint":"…1234")"));
    // The same address is the same node: it is not registered twice, whatever its name.
    LAPILLI_CHECK_EQ(mesh.call("POST", "/api/v1/peers", Json{{"name", "again"}, {"base_url", "https://b.test"}, {"token", "other"}}),
                     std::string(R"(409 {"error":"peer_exists","message":"a peer with the address https://b.test exists"})"));
    mesh.node->peers().create("p9", {"別", "https://c.test", "third", {}, {}, {}});
    LAPILLI_CHECK_EQ(mesh.call("PATCH", "/api/v1/peers/p9", Json{{"base_url", "https://b.test/"}}).substr(0, 4), std::string("409 "));
    LAPILLI_CHECK_EQ(mesh.call("PATCH", "/api/v1/peers/p9", Json{{"base_url", "https://c.test/"}, {"name", "別の名"}}).substr(0, 4), std::string("200 "));
    LAPILLI_CHECK(mesh.node->peers().remove("p9"));
    LAPILLI_CHECK(mesh.call("GET", "/api/v1/peers").find("peer-token") == std::string::npos);
    LAPILLI_CHECK_EQ(mesh.call("PATCH", "/api/v1/peers/none", Json::object()), std::string(R"(404 {"error":"not_found"})"));
    LAPILLI_CHECK(mesh.call("PATCH", "/api/v1/peers/new-id", Json{{"enabled", false}}).find(R"("enabled":false)") != std::string::npos);
    LAPILLI_CHECK_EQ(mesh.call("DELETE", "/api/v1/peers/new-id"), std::string(R"(200 {"ok":true})"));
    LAPILLI_CHECK_EQ(mesh.call("DELETE", "/api/v1/peers/new-id"), std::string(R"(404 {"error":"not_found"})"));
    LAPILLI_CHECK_EQ(mesh.call("PUT", "/api/v1/federation/coverage/web", Json{{"covered", false}}), std::string(R"(200 {"ok":true,"code":"web","covered":false})"));
    LAPILLI_CHECK_EQ(mesh.service->payload()["services"][2]["source"].get<std::string>(), std::string("override"));
    LAPILLI_CHECK_EQ(mesh.call("PUT", "/api/v1/federation/coverage/web", Json{{"covered", nullptr}}), std::string(R"(200 {"ok":true,"code":"web","covered":null})"));
    LAPILLI_CHECK_EQ(mesh.call("PUT", "/api/v1/federation/coverage/web").substr(0, 4), std::string("400 "));
    LAPILLI_CHECK_EQ(mesh.call("PUT", "/api/v1/federation/coverage/none", Json{{"covered", true}}).substr(0, 4), std::string("404 "));
    const std::string own = mesh.call("GET", "/api/v1/federation/self");
    LAPILLI_CHECK(own.find("own-token") == std::string::npos && own.find(R"("mesh_base_urls":["http://127.0.0.1:1"])") != std::string::npos);
    LAPILLI_CHECK_EQ(mesh.call("GET", "/api/v1/overview"), std::string(R"(503 {"error":"snapshot_pending"})"));
    mesh.service->refresh_overview();
    const Json overview = lapilli::json::parse(mesh.call("GET", "/api/v1/overview").substr(4));
    LAPILLI_CHECK_EQ(overview["sites"][0]["services"].size(), std::size_t{4});
}

LAPILLI_TEST("a project is up only when every part was seen up") {
    const auto row = [](const char* code, const char* state, bool observed, bool disabled = false) {
        return Json{{"project", "p"}, {"code", code}, {"name", std::string("name-") + code}, {"state", state}, {"observed", observed},
                    {"version", "1"}, {"startup", nullptr}, {"disabled", disabled}};
    };
    const auto state = [](const Json& rows) {
        const Json group = overview::group_services(rows)[0];
        return group["name"].get<std::string>() + " " + group["state"].get<std::string>() + (group["observed"].get<bool>() ? " seen" : " unseen");
    };
    LAPILLI_CHECK_EQ(state(Json::array({row("a", "up", true), row("p", "up", true)})), std::string("name-p up seen"));
    LAPILLI_CHECK_EQ(state(Json::array({row("a", "up", true), row("b", "down", false)})), std::string("p partial unseen"));
    LAPILLI_CHECK_EQ(state(Json::array({row("a", "down", false)})), std::string("name-a down unseen"));
    LAPILLI_CHECK_EQ(state(Json::array({row("a", "up", true), row("b", "down", true, true)})), std::string("p up seen"));
}
