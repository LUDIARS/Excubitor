// Domain: federation
// The known peers and authenticated monitoring requests.
#include "federation/mesh_claims.hpp"
#include "federation/mesh_node.hpp"
#include "federation/mesh_proof.hpp"
#include "secrets/agent_token.hpp"
#include "secrets/encrypted_blob.hpp"
#include "support/mesh_fixture.hpp"

#include <lapilli/test/check.hpp>

#include <filesystem>

using namespace excubitor;
using namespace excubitor::federation;
namespace http = lapilli::http;

namespace {

template <typename Work>
std::string error_of(Work&& work) {
    try {
        work();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "none";
}

std::string header_of(const http::ClientRequest& request, const std::string& name) {
    for (const auto& [key, value] : request.headers) {
        if (key == name) return value;
    }
    return "none";
}

SignedRequest signed_request() { return {"post", "/api/v1/x?a=1", 1700000000123, "abababababababababababababababab", R"({"a":"日本"})"}; }

} // namespace

LAPILLI_TEST("peers are stored sealed and shown with hints") {
    test::MeshFixture mesh;
    PeerPatch given;
    given.name = "支社";
    given.base_url = "https://b.test//";
    given.token = "long-peer-token";
    given.cf_access_id = "id.access";
    given.cf_access_secret = "cf-secret-value";
    const auto created = mesh.peers->create("p1", given);
    LAPILLI_CHECK_EQ(created.base_url, std::string("https://b.test"));
    LAPILLI_CHECK_EQ(created.token, std::string("long-peer-token"));
    LAPILLI_CHECK(created.enabled);
    const Json view = created.view();
    LAPILLI_CHECK(view["token_hint"].is_null() && view["cf_secret_hint"].is_null() && view["cf_access_id"].is_null());
    LAPILLI_CHECK(lapilli::json::stringify(view).find("long-peer") == std::string::npos);
    const Json raw = mesh.database->with([](db::Database& db) { return db.objects("SELECT * FROM remote_peers"); });
    LAPILLI_CHECK(lapilli::json::stringify(raw).find("long-peer") == std::string::npos);
    LAPILLI_CHECK(lapilli::json::stringify(raw).find("cf-secret") == std::string::npos);
    LAPILLI_CHECK_EQ(mesh.peers->cached().size(), std::size_t{1});

    PeerPatch patch;
    patch.cf_access_secret = "";
    patch.enabled = false;
    const auto changed = mesh.peers->update("p1", patch);
    LAPILLI_CHECK(changed && !changed->cf_access_secret && !changed->enabled && changed->token == "long-peer-token");
    LAPILLI_CHECK(mesh.peers->enabled().empty());
    LAPILLI_CHECK(!mesh.peers->update("absent", patch));
    mesh.peers->mark_result("p1", false, "HTTP 500");
    LAPILLI_CHECK(mesh.peers->get("p1")->last_error == std::optional<std::string>("HTTP 500"));
    mesh.peers->mark_result("p1", true, std::nullopt);
    LAPILLI_CHECK(!mesh.peers->get("p1")->last_error && mesh.peers->get("p1")->last_ok_at);
    LAPILLI_CHECK(mesh.peers->remove("p1"));
    LAPILLI_CHECK(!mesh.peers->remove("p1"));
    LAPILLI_CHECK(mesh.peers->cached().empty());
}

LAPILLI_TEST("plain text from before is sealed at the start, and another key's value reads as none") {
    test::MeshFixture mesh;
    const std::string foreign = lapilli::json::stringify(secrets::seal_encrypted_blob(Json("x"), std::string(32, 'k')));
    mesh.database->with([&foreign](db::Database& db) {
        db.run("INSERT INTO remote_peers (id, name, base_url, token) VALUES ('old', 'a', 'http://a', 'plain-token')");
        db.run("INSERT INTO remote_peers (id, name, base_url, token) VALUES ('foreign', 'b', 'http://b', ?1)", {foreign});
        return 0;
    });
    LAPILLI_CHECK_EQ(mesh.peers->get("old")->token, std::string("plain-token"));
    LAPILLI_CHECK_EQ(mesh.peers->get("foreign")->token, std::string());
    const auto resealed = mesh.peers->reseal_legacy();
    LAPILLI_CHECK_EQ(resealed.resealed, 1);
    LAPILLI_CHECK_EQ(resealed.failed, 0);
    LAPILLI_CHECK_EQ(mesh.peers->reseal_legacy().resealed, 0);
    LAPILLI_CHECK_EQ(mesh.peers->get("old")->token, std::string("plain-token"));
}

LAPILLI_TEST("signatures are Node's") {
    const auto request = signed_request();
    const std::string signature = "7706cbf5b23b642a11a48874e3be08bfaa63a3050156f7f072c4e3bd528b2b91";
    LAPILLI_CHECK_EQ(sign_with_token("tok", request), signature);
    LAPILLI_CHECK(verify_with_token("tok", request, signature));
    LAPILLI_CHECK(!verify_with_token("other", request, signature));
    LAPILLI_CHECK(!verify_with_token("tok", request, ""));

    const std::string proof = sign_proof(test::mesh_private_key(), request, "b/excubitor", "cr-token");
    LAPILLI_CHECK_EQ(proof, std::string("iN1j6Df751gVuOtLXOYaIwusEXIZtl4lF7IASncfUSP12GOv1Vv4TiZpSoD9Oin1oVBDCl8l8HQpbAa1cs6JAg"));
    LAPILLI_CHECK(verify_proof(test::kMeshPublicKey, request, "b/excubitor", "cr-token", proof));
    LAPILLI_CHECK(!verify_proof(test::kMeshPublicKey, request, "c/excubitor", "cr-token", proof));
    LAPILLI_CHECK(!verify_proof(test::kMeshPublicKey, request, "b/excubitor", "other", proof));
    LAPILLI_CHECK(!verify_proof(test::kMeshPublicKey, request, "b/excubitor", "cr-token", proof + "AA"));
    LAPILLI_CHECK(!verify_proof("no key", request, "b/excubitor", "cr-token", proof));
    LAPILLI_CHECK_EQ(error_of([&] { sign_proof("no key", request, "b/excubitor", "t"); }), std::string("mesh_ed25519_key_required"));
    LAPILLI_CHECK_EQ(token_headers("tok", "本社", request)[0].second, std::string("%E6%9C%AC%E7%A4%BE"));
}

LAPILLI_TEST("the policy: nothing, the migration switch, the administrator's file") {
    test::MeshFixture mesh;
    LAPILLI_CHECK_EQ(error_of([&] { read_mesh_policy(mesh.env); }), std::string(kMeshNotConfigured));
    LAPILLI_CHECK_EQ(describe_mesh_auth(mesh.env)["mode"].get<std::string>(), std::string("unconfigured"));
    mesh.migrate();
    LAPILLI_CHECK(!read_mesh_policy(mesh.env).legacy_monitor("anyone"));
    LAPILLI_CHECK(describe_mesh_auth(mesh.env)["legacy_monitor_peers"].empty());
    LAPILLI_CHECK_EQ(describe_mesh_auth(mesh.env)["reason"].get<std::string>(), std::string("移行中"));
    mesh.write_policy(R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor"},"p2":{"mode":"legacy-monitor"}})");
    const auto policy = read_mesh_policy(mesh.env);
    LAPILLI_CHECK(policy.config && !policy.legacy_monitor("p1") && policy.legacy_monitor("p2") && !policy.legacy_monitor("p3"));
    LAPILLI_CHECK_EQ(describe_mesh_auth(mesh.env)["mode"].get<std::string>(), std::string("legacy-monitor"));
    LAPILLI_CHECK_EQ(describe_mesh_auth(mesh.env)["warning"].get<std::string>(),
                     std::string("1 拠点が legacy-monitor (共有鍵・監視のみ) のままです。cr-v1 へ移行してください"));
    // Where a peer is in the connections between services.
    mesh.write_policy(R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor","link":{"service":"excubitor-b","url":"wss://b.test:17336"}}})");
    const auto linked = read_mesh_policy(mesh.env);
    LAPILLI_CHECK(linked.config && linked.config->peer("p1")->link && linked.config->peer("p1")->link->url == "wss://b.test:17336");
    LAPILLI_CHECK_EQ(linked.config->linked_peer("excubitor-b").value_or(""), std::string("p1"));
    LAPILLI_CHECK(!linked.config->linked_peer("concordia"));
    // A broken file never falls back to the migration switch.
    for (const char* peers : {R"({"p1":{"mode":"cr-v1","subject":"a/excubitor","audience":"a/excubitor"}})",
                              R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"c/excubitor"}})",
                              R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor","link":{"service":"excubitor-b","url":"ws://b.test"}}})",
                              R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor","link":{"service":"excubitor-b","url":"wss://user:word@b.test"}}})",
                              R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor","link":{"service":"excubitor-b"}}})",
                              R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor","link":{"service":"excubitor-b","url":"wss://b.test"}},
                                  "p2":{"mode":"cr-v1","subject":"c/excubitor","audience":"c/excubitor","link":{"service":"excubitor-b","url":"wss://c.test"}}})",
                              R"({"p1":{"mode":"disabled","extra":1}})", R"({"p1":{"mode":"open"}})"}) {
        mesh.write_policy(peers);
        LAPILLI_CHECK_EQ(describe_mesh_auth(mesh.env)["mode"].get<std::string>(), std::string("invalid"));
    }
    mesh.env.set("EXCUBITOR_MESH_SECURITY_FILE", "");
    mesh.dir.write("Excubitor/mesh-legacy-monitor.json", R"({"version":1,"mode":"open"})");
    LAPILLI_CHECK_EQ(error_of([&] { read_mesh_policy(mesh.env); }), std::string("legacy_monitor_migration_invalid"));
}

LAPILLI_TEST("claims are for this node, this workload and a short time") {
    const Json grants = Json::array({Json{{"action", "vault"}, {"resource", "service:demo"}, {"keys", Json::array({"A", "B"})}}});
    const long long now = 1767312010000;
    const auto good = validate_claims(test::mesh_claims(grants), "a/excubitor", "b/excubitor", now);
    LAPILLI_CHECK_EQ(good.expires_at, 1767312060000LL);
    const auto refused = [&](Json claims, long long at) { return error_of([&] { validate_claims(claims, "a/excubitor", "b/excubitor", at); }); };
    const std::string invalid = "invalid_workload_claims";
    LAPILLI_CHECK_EQ(refused(test::mesh_claims(grants), now + 60'000), invalid);
    LAPILLI_CHECK_EQ(refused(test::mesh_claims(grants), now - 60'000), invalid);
    LAPILLI_CHECK_EQ(refused(test::mesh_claims(grants, "x"), now), std::string("invalid_workload_key"));
    for (const auto& [key, value] : std::vector<std::pair<std::string, Json>>{
             {"aud", "c/excubitor"}, {"sub", "c/excubitor"}, {"exp", "2026-01-02T00:02:00.000Z"}, {"extra", 1}, {"grants", Json::object()}}) {
        Json claims = test::mesh_claims(grants);
        claims[key] = value;
        LAPILLI_CHECK_EQ(refused(claims, now), invalid);
    }
    const Caller caller{"p1", "支社", "cr-v1", "b/excubitor", "a/excubitor", good.expires_at, good.grants};
    LAPILLI_CHECK_EQ(caller.vault_keys("demo", now).size(), std::size_t{2});
    LAPILLI_CHECK(caller.vault_keys("other", now).empty());
    LAPILLI_CHECK(caller.vault_keys("demo", good.expires_at).empty());
    LAPILLI_CHECK(!caller.may_monitor(now));
    const Caller legacy{"p1", "支社", "legacy-monitor", std::nullopt, std::nullopt, 0, {}};
    LAPILLI_CHECK(legacy.may_monitor(now) && legacy.vault_keys("demo", now).empty());
}

LAPILLI_TEST("requests carry the proof the policy asks for") {
    test::MeshFixture mesh;
    auto peer = mesh.add_peer("p1");
    const auto client = mesh.client();
    LAPILLI_CHECK(client.health(peer, std::chrono::seconds(1)).error == std::optional<std::string>("peer_auth_not_configured"));

    mesh.migrate();
    LAPILLI_CHECK(!client.health(peer, std::chrono::milliseconds(100)).ok);
    mesh.write_policy(R"({"p1":{"mode":"legacy-monitor"}})");
    LAPILLI_CHECK(client.health(peer, std::chrono::seconds(1)).ok);
    LAPILLI_CHECK_EQ(mesh.sent.back().url, std::string("https://b.test/api/v1/federation/health"));
    LAPILLI_CHECK_EQ(header_of(mesh.sent.back(), "authorization"), std::string("Bearer peer-token"));
    const SignedRequest sent{"GET", "/api/v1/federation/health", mesh.now, header_of(mesh.sent.back(), kNonceHeader), ""};
    LAPILLI_CHECK(verify_with_token("mesh-token", sent, header_of(mesh.sent.back(), kSignatureHeader)));
    mesh.write_policy(R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor"}})");
    mesh.sent.clear();
    LAPILLI_CHECK(client.health(peer, std::chrono::milliseconds(100)).denied());
    LAPILLI_CHECK(mesh.sent.empty());
    MeshClient::Call disallowed;
    disallowed.path = "/api/v1/federation/vault/env";
    disallowed.method = "POST";
    LAPILLI_CHECK(client.call(peer, disallowed).denied());
    LAPILLI_CHECK(mesh.sent.empty());
    mesh.write_policy(R"({"p1":{"mode":"legacy-monitor"}})");
    mesh.peer = [](const auto&) { return test::MeshFixture::answer(403, R"({"error":"do-not-persist"})"); };
    const auto refused = client.health(peer, std::chrono::milliseconds(100));
    LAPILLI_CHECK(refused.denied() && refused.error == std::optional<std::string>("peer_denied") && refused.data.is_null());
}

LAPILLI_TEST("monitoring reads the existing token without creating one") {
    test::MeshFixture mesh;
    LAPILLI_CHECK(secrets::read_mesh_token(mesh.env).empty());
    LAPILLI_CHECK(!std::filesystem::exists(secrets::mesh_token_path(mesh.env)));
    mesh.dir.write("Excubitor/mesh.token", " existing \n");
    LAPILLI_CHECK_EQ(secrets::read_mesh_token(mesh.env), std::string("existing"));
    mesh.env.set("EXCUBITOR_MESH_TOKEN", "given");
    LAPILLI_CHECK_EQ(secrets::read_mesh_token(mesh.env), std::string("given"));
}
