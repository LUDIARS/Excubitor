// Domain: federation
// Stage 5g: the door for other nodes, this node's health answer, the rounds over the peers, the alerts and the
// screens' routes (src/federation/*.test.ts, src/overview/model.test.ts).
#include "backend/federation_routes.hpp"
#include "federation/mesh_listener.hpp"
#include "federation/mesh_service.hpp"
#include "federation/mesh_view.hpp"
#include "overview/overview.hpp"
#include "support/mesh_fixture.hpp"

#include <lapilli/test/check.hpp>

#include <algorithm>
#include <functional>
#include <utility>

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
    std::unique_ptr<MeshNode> node;
    std::unique_ptr<MeshService> service;
    std::shared_ptr<monitor::HealthRound> round = std::make_shared<monitor::HealthRound>();
    /** What Cernere answers an introspection with; 0 = no answer. */
    int authority_status = 200;
    std::function<long long()> monitoring_clock;
    be::ApiRouter router{be::ApiRouterOptions{{}, {}, [](int, const std::string&, const Json&) {}, [] { return std::string("id"); }, [] { return 0LL; }}};

    explicit ServiceFixture(bool monitoring_enabled = true) {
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
        const auto quiet = [](const std::string&, int, const std::string&, const Json&) {};
        node = std::make_unique<MeshNode>(env, *database, [this](const http::ClientRequest& request) {
            if (request.url == "https://cr.test/token") return answer(200, R"({"access_token":"cr-token"})");
            if (request.url == "https://cr.test/introspect" && authority_status == 0) throw http::FetchError(http::FetchErrorKind::timeout, "timeout");
            if (request.url == "https://cr.test/introspect" && authority_status != 200) return answer(authority_status, "{}");
            if (request.url == "https://cr.test/introspect") return answer(200, lapilli::json::stringify(Json{{"active", true}, {"claims", claims}}));
            return peer(request);
        });
        MeshServiceOptions options;
        options.env = &env;
        options.monitoring_enabled = monitoring_enabled;
        options.node = node.get();
        options.database = database.get();
        options.catalog = &catalog;
        options.self.node = "本社";
        options.self.platform = platform_info("host", "v22");
        options.self.git_branch = "main";
        options.version = [] { return std::string("9.9.9"); };
        options.health = [this] { return round; };
        options.alerts = [] { return Json::array(); };
        options.listener = [] { return ListenerStatus{true, {"127.0.0.1:1"}, std::nullopt}; };
        const auto clock = [this] { return monitoring_clock ? monitoring_clock() : now; };
        options.now_ms = clock;
        options.log = quiet;
        service = std::make_unique<MeshService>(std::move(options));
        be::add_federation_routes(router, {&env, service.get(), &node->peers(), database.get(), "本社",
                                           [] { return ListenerStatus{true, {"127.0.0.1:1"}, std::nullopt}; },
                                           clock});
    }

    static be::HttpRequest request(const std::string& method, const std::string& target, const std::string& body = {}, http::Headers headers = {}) {
        be::HttpRequest out;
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
    be::HttpRequest proven(const std::string& method, const std::string& path, const std::string& body = {}) const {
        auto out = request(method, path, body, proof_headers(test::mesh_private_key(), "b/excubitor", "a/excubitor", "cr-token", parts(method, path, body)));
        out.https = true;
        return out;
    }
    /** As a peer with the shared token signs it; the header's token is this node's, the signature's the peer's own. */
    be::HttpRequest shared(const std::string& method, const std::string& path, const std::string& peer_token = "peer-token") const {
        auto headers = token_headers(peer_token, "b", parts(method, path));
        headers.emplace_back("authorization", "Bearer own-token");
        auto out = request(method, path, {}, headers);
        out.https = true;
        return out;
    }
    std::string ask(const be::HttpRequest& given) {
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
    mesh.write_policy(R"({"p1":{"mode":"legacy-monitor"}})");
    mesh.node->peers().create("p1", {"支社", "https://b.test", "peer-token", {}, {}, {}});
    mesh.service->refresh_monitoring();
    mesh.service->refresh_payload();
    const auto good = mesh.shared("GET", "/api/v1/federation/node");
    auto clear = good;
    clear.https = false;
    LAPILLI_CHECK_EQ(mesh.ask(clear), std::string(R"(403 {"error":"mesh_https_required"})"));
    LAPILLI_CHECK_EQ(mesh.ask(good).substr(0, 4), std::string("200 "));
    LAPILLI_CHECK_EQ(mesh.ask(good), std::string(R"(401 {"error":"replayed_request"})"));
    LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("GET", "/api/v1/federation/node", "other")), std::string(R"(403 {"error":"peer_not_registered"})"));
    LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("POST", "/api/v1/federation/operations")), std::string("none"));
    LAPILLI_CHECK_EQ(mesh.ask(ServiceFixture::request("GET", "/api/v1/federation/node")), std::string(R"(401 {"error":"signature_required"})"));
    auto unknown = mesh.shared("GET", "/api/v1/federation/node");
    unknown.headers.back().second = "Bearer wrong";
    LAPILLI_CHECK_EQ(mesh.ask(unknown), std::string(R"(401 {"error":"unauthorized"})"));
    auto late = mesh.shared("GET", "/api/v1/federation/node");
    mesh.now += 6 * 60'000;
    LAPILLI_CHECK_EQ(mesh.ask(late), std::string(R"(401 {"error":"stale_request"})"));
    LAPILLI_CHECK_EQ(mesh.ask(ServiceFixture::request("GET", "/api/v1/federation/other")), std::string("none"));
}

LAPILLI_TEST("workload monitoring requiring credential exchange stays closed") {
    ServiceFixture mesh;
    mesh.use_cr();
    mesh.node->peers().create("p1", {"site", "https://b.test", "peer-token", {}, {}, {}});
    mesh.service->refresh_monitoring();
    LAPILLI_CHECK_EQ(mesh.ask(mesh.proven("GET", "/api/v1/federation/node")),
                     std::string(R"(403 {"error":"credential_exchange_disabled"})"));
    LAPILLI_CHECK(mesh.service->monitoring_peers().empty());
}

LAPILLI_TEST("this node's health answer holds the last round and is the contract its peers check") {
    ServiceFixture mesh;
    mesh.service->refresh_payload();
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
    LAPILLI_CHECK(payload["operations"].empty());

    const PeerCallResult answer{true, 200, payload, std::nullopt};
    const auto outcome = classify_peer_response(answer, 12);
    LAPILLI_CHECK_EQ(outcome.error.value_or("none"), std::string("none"));
    // The same values; only the order of the keys is the contract's own.
    const auto sorted = [](const Json& value) { return nlohmann::json::parse(lapilli::json::stringify(value)).dump(); };
    LAPILLI_CHECK_EQ(sorted(*outcome.payload), sorted(payload));

    // Nothing is collected for a request: before the first copy there is none.
    ServiceFixture cold;
    cold.write_policy(R"({"p1":{"mode":"legacy-monitor"}})");
    cold.node->peers().create("p1", {"支社", "https://b.test", "peer-token", {}, {}, {}});
    cold.service->refresh_monitoring();
    LAPILLI_CHECK_EQ(cold.ask(cold.shared("GET", "/api/v1/federation/health")), std::string(R"(503 {"error":"snapshot_pending"})"));
    cold.service->refresh_payload();
    LAPILLI_CHECK_EQ(cold.ask(cold.shared("GET", "/api/v1/federation/health")).substr(0, 14), std::string(R"(200 {"schema":)"));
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
    LAPILLI_CHECK_EQ(*old.error, std::string("incompatible_health_schema"));
    const auto broken = classify_peer_response({true, 200, Json{{"schema", 2}, {"node", ""}}, std::nullopt}, 5);
    LAPILLI_CHECK(!broken.ok && broken.error == std::optional<std::string>("invalid_health_payload"));
}

LAPILLI_TEST("a round asks every enabled peer and tells what it means") {
    ServiceFixture mesh;
    mesh.write_policy(R"({"p1":{"mode":"legacy-monitor"}})");
    mesh.node->peers().create("p1", {"支社", "https://b.test", "peer-token", {}, {}, {}});
    PeerPatch off{"休止", "https://c.test", "t", {}, {}, false};
    mesh.node->peers().create("p2", off);
    mesh.node->peers().create("p3", {"未許可", "https://d.test", "t", {}, {}, {}});
    mesh.service->refresh_monitoring();
    mesh.service->refresh_payload();
    Json theirs = mesh.service->payload();
    theirs["host"] = Json{{"cpu_pct", 12}, {"synthetic_private_field", "synthetic-private-marker"}};
    theirs["links"] = Json::array({Json{{"node", "unapproved-third"}, {"status", "up"},
        {"latency_ms", nullptr}, {"checked_at", nullptr}, {"last_ok_at", nullptr}, {"error", nullptr}}});
    theirs["node"] = "site-b";
    theirs["alerts"] = Json::array({Json{{"key", "memory"}, {"kind", "memory"}, {"level", "warn"}, {"message", "メモリ 91%"}, {"value_pct", 91}, {"threshold_pct", 90}, {"since", 1}}});
    int asked = 0;
    mesh.peer = [&](const http::ClientRequest&) {
        ++asked;
        return test::MeshFixture::answer(200, lapilli::json::stringify(theirs));
    };
    mesh.service->poll_peers();
    LAPILLI_CHECK_EQ(asked, 1);
    LAPILLI_CHECK(mesh.call("POST", "/api/v1/peers/p3/test").find("peer_auth_not_configured") != std::string::npos);
    LAPILLI_CHECK_EQ(asked, 1);
    LAPILLI_CHECK(!mesh.node->peers().get("p3")->last_error.has_value());
    LAPILLI_CHECK(mesh.node->peers().get("p1")->last_ok_at.has_value());

    mesh.peer = [](const http::ClientRequest&) { return test::MeshFixture::answer(500, "{}"); };
    mesh.now += 20'000;
    mesh.service->poll_peers();
    const auto state = mesh.service->peer_states()[0];
    LAPILLI_CHECK(state.status == "down" && state.payload && state.error == std::optional<std::string>("peer_http_error"));
    const Json view = lapilli::json::parse(mesh.call("GET", "/api/v1/federation/mesh").substr(4));
    LAPILLI_CHECK_EQ(view["nodes"].size(), std::size_t{2});
    LAPILLI_CHECK(view.dump().find("synthetic-private-marker") == std::string::npos);
    LAPILLI_CHECK(view.dump().find("unapproved-third") == std::string::npos);
    const auto remote = std::find_if(view["nodes"].begin(), view["nodes"].end(), [](const Json& node) { return node["node"] == "site-b"; });
    LAPILLI_CHECK(remote != view["nodes"].end());
    if (remote != view["nodes"].end()) LAPILLI_CHECK((*remote)["stale"].get<bool>());
    LAPILLI_CHECK_EQ(lapilli::json::stringify(view["coverage"][2]["managed_by"]), std::string(R"(["本社","site-b"])"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(view["coverage"][2]["issues"]), std::string(R"(["duplicate_managed"])"));
    const Json older = lapilli::json::parse(mesh.call("GET", "/api/v1/federation/services").substr(4));
    LAPILLI_CHECK_EQ(older["peers"][0]["base_url"].get<std::string>(), std::string("https://b.test"));
    LAPILLI_CHECK(!older["peers"][0]["ok"].get<bool>());
    LAPILLI_CHECK_EQ(mesh.call("POST", "/api/v1/peers/p1/test"),
                     std::string(R"(200 {"ok":false,"status":500,"link":"down","latency_ms":0,"error":"peer_http_error","node":null})"));
    const auto last_error = mesh.node->peers().get("p1")->last_error;
    mesh.peer = [](const auto&) { return test::MeshFixture::answer(403, R"({"error":"must-not-be-copied"})"); };
    const auto refused = mesh.service->probe("p1");
    LAPILLI_CHECK(refused.error == std::optional<std::string>("peer_denied"));
    LAPILLI_CHECK(mesh.node->peers().get("p1")->last_error == last_error);
    LAPILLI_CHECK(!mesh.service->peer_states().front().payload);
    for (const auto& [status, body, expected] : {
            std::tuple{503, R"({"error":"authority_unavailable"})", "unauthorized"},
            std::tuple{403, R"({"error":"peer_not_registered"})", "unregistered"}}) {
        mesh.peer = [status, body](const auto&) { return test::MeshFixture::answer(status, body); };
        const auto outcome = mesh.service->probe("p1");
        LAPILLI_CHECK_EQ(outcome.status, std::string(expected));
        LAPILLI_CHECK(mesh.node->peers().get("p1")->last_error == last_error);
    }
    mesh.service->refresh_overview();
    mesh.service->refresh_payload();
    mesh.write_policy(R"({"p1":{"mode":"disabled"}})");
    mesh.service->refresh_monitoring();
    LAPILLI_CHECK(mesh.service->overview()->at("sites").size() == 1);
    LAPILLI_CHECK(mesh.service->payload().at("links").empty());
    LAPILLI_CHECK(mesh.service->peer_states().empty());
    LAPILLI_CHECK(mesh.call("GET", "/api/v1/peers").find("支社") == std::string::npos);
}

LAPILLI_TEST("safe mode blocks both background and manual monitoring") {
    ServiceFixture mesh(false);
    mesh.write_policy(R"({"p1":{"mode":"legacy-monitor"}})");
    mesh.node->peers().create("p1", {"site", "https://b.test", "peer-token", {}, {}, {}});
    int asked = 0;
    mesh.peer = [&asked](const auto&) {
        ++asked;
        return test::MeshFixture::answer(200, "{}");
    };
    mesh.service->poll_peers();
    LAPILLI_CHECK_EQ(mesh.service->probe("p1").error.value_or(""), std::string("peer_auth_not_configured"));
    LAPILLI_CHECK(mesh.service->monitoring_peers().empty());
    LAPILLI_CHECK_EQ(asked, 0);
    LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("GET", "/api/v1/federation/node")), std::string(R"(403 {"error":"monitoring_disabled"})"));
}

LAPILLI_TEST("without synchronized revocation peer monitoring stays closed through external writes") {
    ServiceFixture mesh(false);
    mesh.write_policy(R"({"p1":{"mode":"legacy-monitor"}})");
    mesh.node->peers().create("p1", {"site", "https://b.test", "peer-token", {}, {}, {}});
    int asked = 0;
    mesh.peer = [&](const auto&) {
        ++asked;
        return test::MeshFixture::answer(200, "{}");
    };

    const auto check_closed = [&] {
        mesh.service->refresh_monitoring();
        mesh.service->poll_peers();
        LAPILLI_CHECK(!mesh.service->monitoring_enabled());
        LAPILLI_CHECK_EQ(mesh.service->auth_status().at("mode").get<std::string>(), std::string("disabled"));
        LAPILLI_CHECK(mesh.service->monitoring_peers().empty());
        LAPILLI_CHECK(mesh.service->peer_states().empty());
        LAPILLI_CHECK(!mesh.service->probe("p1").ok);
        LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("GET", "/api/v1/federation/health")),
                         std::string(R"(403 {"error":"monitoring_disabled"})"));
        LAPILLI_CHECK_EQ(mesh.ask(mesh.shared("GET", "/api/v1/federation/node")),
                         std::string(R"(403 {"error":"monitoring_disabled"})"));
        LAPILLI_CHECK_EQ(asked, 0);
    };

    // This connection represents a writer that cannot notify the service.
    db::Database external(mesh.dir.file("excubitor.sqlite"));
    check_closed();
    external.run("UPDATE remote_peers SET enabled = 0 WHERE id = 'p1'");
    check_closed();
    // The stored timestamp is identical on both sides of this change.
    external.run("UPDATE remote_peers SET enabled = 1 WHERE id = 'p1'");
    check_closed();

    bool update_failed = false;
    try {
        external.run("UPDATE remote_peers SET enabled = NULL WHERE id = 'p1'");
    } catch (const std::exception&) {
        update_failed = true;
    }
    LAPILLI_CHECK(update_failed);
    check_closed();

    const auto peer = mesh.node->peers().get("p1");
    LAPILLI_CHECK(peer && peer->enabled && !peer->last_ok_at && !peer->last_error);
    mesh.service->refresh_payload();
    mesh.service->refresh_overview();
    LAPILLI_CHECK_EQ(mesh.service->payload().at("node").get<std::string>(), std::string("本社"));
    LAPILLI_CHECK(mesh.service->payload().at("links").empty());
    const auto overview = mesh.service->overview();
    LAPILLI_CHECK(overview && overview->at("sites").size() == 1);
    LAPILLI_CHECK(mesh.call("GET", "/api/v1/overview").starts_with("200 "));
    LAPILLI_CHECK(mesh.call("GET", "/api/v1/federation/mesh").starts_with("200 "));
}

LAPILLI_TEST("a local observation expires by monotonic time and only a new round restores it") {
    monitor::LocalObservation observation;
    const monitor::LocalObservation::Clock::time_point start{};
    auto round = std::make_shared<monitor::HealthRound>();
    round->completed_at = 1'000;
    round->interval_ms = 10'000;
    observation.capture(round, 1'000, start);
    LAPILLI_CHECK(!observation.read(round, 1'000, start + std::chrono::milliseconds(90'000)).stale);

    const auto expired = start + std::chrono::milliseconds(90'001);
    LAPILLI_CHECK(observation.read(round, 1'000, expired).stale);
    observation.capture(round, 1'000, expired);
    LAPILLI_CHECK(observation.read(round, 1'000, expired).stale);

    const auto next = std::make_shared<monitor::HealthRound>(*round);
    observation.capture(next, 1'000, expired);
    LAPILLI_CHECK(!observation.read(next, 1'000, expired).stale);
    LAPILLI_CHECK(observation.read(round, 1'000, expired).stale);
}

LAPILLI_TEST("local monitoring routes age cached observations and recover after new observations") {
    ServiceFixture mesh(false);
    const auto get = [&mesh](const char* path) {
        const auto response = mesh.call("GET", path);
        LAPILLI_CHECK(response.starts_with("200 "));
        return lapilli::json::parse(response.substr(4));
    };
    const auto web_entry = [](const Json& rows) {
        const auto row = std::find_if(rows.begin(), rows.end(), [](const Json& value) { return value["code"] == "web"; });
        return row == rows.end() ? Json(nullptr) : *row;
    };
    const auto refresh = [&mesh] {
        mesh.service->refresh_payload();
        mesh.service->refresh_overview();
    };
    const auto check_views = [&](bool stale) {
        const Json view = get("/api/v1/federation/mesh");
        LAPILLI_CHECK_EQ(view["nodes"].size(), std::size_t{1});
        LAPILLI_CHECK_EQ(view["nodes"][0]["stale"].get<bool>(), stale);
        LAPILLI_CHECK_EQ(view["nodes"][0]["status"].get<std::string>(), std::string(stale ? "pending" : "up"));
        const Json row = web_entry(view["coverage"]);
        LAPILLI_CHECK(!row.is_null());
        if (!row.is_null()) {
            LAPILLI_CHECK_EQ(row["nodes"][0]["stale"].get<bool>(), stale);
            LAPILLI_CHECK_EQ(row["nodes"][0]["health"].get<std::string>(), std::string(stale ? "unknown" : "up"));
        }

        const Json coverage = get("/api/v1/federation/coverage");
        LAPILLI_CHECK_EQ(coverage["stale"].get<bool>(), stale);
        const Json web = web_entry(coverage["services"]);
        LAPILLI_CHECK(!web.is_null());
        if (!web.is_null()) LAPILLI_CHECK_EQ(web["health"]["state"].get<std::string>(), std::string(stale ? "unknown" : "up"));

        const Json overview = get("/api/v1/overview");
        LAPILLI_CHECK_EQ(overview["sites"].size(), std::size_t{1});
        const Json& local = overview["sites"][0];
        LAPILLI_CHECK_EQ(local["stale"].get<bool>(), stale);
        const auto site = std::find_if(local["services"].begin(), local["services"].end(),
                                       [](const Json& item) { return item["code"] == "site"; });
        LAPILLI_CHECK(site != local["services"].end());
        if (site != local["services"].end()) {
            LAPILLI_CHECK_EQ((*site)["observed"].get<bool>(), !stale);
            LAPILLI_CHECK_EQ((*site)["state"].get<std::string>(), std::string(stale ? "down" : "up"));
        }
    };

    const auto publish_round = [&mesh](long long completed_at, long long interval_ms, std::optional<long long> started_at = std::nullopt) {
        auto round = std::make_shared<monitor::HealthRound>(*mesh.round);
        round->started_at = started_at.value_or(completed_at);
        round->completed_at = completed_at;
        round->interval_ms = interval_ms;
        mesh.round = std::move(round);
    };
    publish_round(0, 60'000);
    refresh();
    check_views(true);
    publish_round(mesh.now + 5'000, 60'000);
    refresh();
    check_views(true);
    mesh.now += 5'000;
    refresh();
    check_views(true);

    publish_round(mesh.now, 60'000);
    mesh.service->refresh_payload();
    check_views(true);
    mesh.service->refresh_overview();
    check_views(false);

    const auto observed_at = mesh.now;
    mesh.now += 10'001; // The separate peer timeout is 10 seconds.
    refresh();
    check_views(false);
    LAPILLI_CHECK_EQ(get("/api/v1/federation/mesh")["nodes"][0]["last_ok_at"].get<long long>(), observed_at);
    mesh.now = observed_at + 180'001;
    check_views(true);
    mesh.now -= 2;
    refresh();
    check_views(true);

    publish_round(mesh.now, 10'000);
    refresh();
    check_views(false);
    mesh.now += 90'001;
    check_views(true);
    publish_round(mesh.now, 10'000);
    refresh();
    check_views(false);

    const long long completed_at = mesh.now;
    mesh.now -= 5'000;
    check_views(true);
    LAPILLI_CHECK(get("/api/v1/federation/mesh")["nodes"][0]["last_ok_at"].is_null());
    mesh.now = completed_at;
    refresh();
    check_views(true);

    // The wall clock moved back during the next round.
    publish_round(mesh.now, 10'000, mesh.now + 5'000);
    refresh();
    check_views(true);
    LAPILLI_CHECK(get("/api/v1/federation/mesh")["nodes"][0]["last_ok_at"].is_null());
    mesh.now += 5'000;
    refresh();
    check_views(true);

    const long long recovered_at = mesh.now;
    publish_round(recovered_at, 10'000);
    mesh.now += 500;
    refresh();
    check_views(false);
    LAPILLI_CHECK_EQ(get("/api/v1/federation/mesh")["nodes"][0]["last_ok_at"].get<long long>(), recovered_at);
}

LAPILLI_TEST("mesh renders at the same time used to assess local freshness") {
    for (const auto& [age, clock_shift] : {std::pair{0LL, -5'000LL}, std::pair{180'000LL, 1LL}}) {
        ServiceFixture mesh(false);
        mesh.round->started_at = mesh.round->completed_at = mesh.now;
        const long long observed_at = mesh.now;
        mesh.service->refresh_payload();
        mesh.service->refresh_overview();

        const auto get = [&mesh](const char* path) {
            const auto response = mesh.call("GET", path);
            LAPILLI_CHECK(response.starts_with("200 "));
            return lapilli::json::parse(response.substr(4));
        };
        const long long sampled_at = observed_at + age;
        int clock_reads = 0;
        mesh.monitoring_clock = [&] {
            return clock_reads++ == 0 ? sampled_at : sampled_at + clock_shift;
        };

        const Json view = get("/api/v1/federation/mesh");
        mesh.monitoring_clock = {};
        LAPILLI_CHECK_EQ(clock_reads, 1);
        LAPILLI_CHECK_EQ(view["generated_at"].get<long long>(), sampled_at);
        const Json& local = view["nodes"][0];
        LAPILLI_CHECK(!local["stale"].get<bool>());
        LAPILLI_CHECK_EQ(local["status"].get<std::string>(), std::string("up"));
        LAPILLI_CHECK_EQ(local["last_ok_at"].get<long long>(), observed_at);
        const auto& rows = view["coverage"];
        const auto web = std::find_if(rows.begin(), rows.end(), [](const Json& row) { return row["code"] == "web"; });
        LAPILLI_CHECK(web != rows.end());
        if (web != rows.end()) LAPILLI_CHECK_EQ((*web)["nodes"][0]["health"].get<std::string>(), std::string("up"));

        mesh.now = sampled_at + clock_shift;
        const Json next = get("/api/v1/federation/mesh");
        LAPILLI_CHECK_EQ(next["generated_at"].get<long long>(), mesh.now);
        LAPILLI_CHECK(next["nodes"][0]["stale"].get<bool>());
        if (clock_shift < 0) LAPILLI_CHECK(next["nodes"][0]["last_ok_at"].is_null());
        LAPILLI_CHECK(get("/api/v1/federation/coverage")["stale"].get<bool>());
        LAPILLI_CHECK(get("/api/v1/overview")["sites"][0]["stale"].get<bool>());
    }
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
    LAPILLI_CHECK_EQ(entry("node.example:99"), std::string("not an address: \"node.example\""));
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
        out.handle = [](const be::HttpRequest& request) { return be::json_response(Json{{"https", request.https}, {"bytes", request.body.size()}}); };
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
    LAPILLI_CHECK(!MeshListener([&] { auto out = options(); out.env = &clear; return out; }()).status().enabled);
    MeshListener guarded(options());
    guarded.start();
    LAPILLI_CHECK_EQ(ask("/small", 1), std::string(R"(403 {"error":"forbidden"})"));
}

LAPILLI_TEST("the peers' routes check what they are given and never show a secret") {
    ServiceFixture mesh;
    mesh.node->peers().create("p1", {"支社", "https://b.test", "peer-token-1234", {}, {}, {}});
    LAPILLI_CHECK(mesh.call("GET", "/api/v1/peers").find("peer-token") == std::string::npos);
    LAPILLI_CHECK(!mesh.call("DELETE", "/api/v1/peers/p1").starts_with("2"));
    LAPILLI_CHECK(!mesh.call("PUT", "/api/v1/federation/coverage/web", Json{{"covered", false}}).starts_with("2"));
    LAPILLI_CHECK(mesh.node->peers().get("p1").has_value());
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
