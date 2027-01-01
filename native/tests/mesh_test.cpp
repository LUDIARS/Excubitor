// Domain: federation
// Stage 5g: the other nodes as this one knows and calls them, and the Vault values from the head office
// (src/federation/store.test.ts, security/*.test.ts, request-signature.test.ts, src/vault/vault.test.ts).
#include "federation/mesh_claims.hpp"
#include "federation/mesh_node.hpp"
#include "federation/mesh_proof.hpp"
#include "secrets/agent_token.hpp"
#include "secrets/encrypted_blob.hpp"
#include "support/mesh_fixture.hpp"
#include "vault/vault_source.hpp"

#include <lapilli/test/check.hpp>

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
    LAPILLI_CHECK_EQ(view["token_hint"].get<std::string>(), std::string("…oken"));
    LAPILLI_CHECK_EQ(view["cf_secret_hint"].get<std::string>(), std::string("…alue"));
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
    LAPILLI_CHECK(read_mesh_policy(mesh.env).legacy_monitor("anyone"));
    LAPILLI_CHECK(describe_mesh_auth(mesh.env)["legacy_monitor_peers"].is_null());
    LAPILLI_CHECK_EQ(describe_mesh_auth(mesh.env)["reason"].get<std::string>(), std::string("移行中"));
    mesh.write_policy(R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor"},"p2":{"mode":"legacy-monitor"}})");
    const auto policy = read_mesh_policy(mesh.env);
    LAPILLI_CHECK(policy.config && !policy.legacy_monitor("p1") && policy.legacy_monitor("p2") && !policy.legacy_monitor("p3"));
    LAPILLI_CHECK_EQ(describe_mesh_auth(mesh.env)["mode"].get<std::string>(), std::string("cr-v1"));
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
    LAPILLI_CHECK(client.health(peer, std::chrono::seconds(1)).error == std::optional<std::string>(kMeshNotConfigured));

    mesh.migrate();
    LAPILLI_CHECK(client.health(peer, std::chrono::seconds(1)).ok);
    LAPILLI_CHECK_EQ(mesh.sent.back().url, std::string("https://b.test/api/v1/federation/health"));
    LAPILLI_CHECK_EQ(header_of(mesh.sent.back(), "authorization"), std::string("Bearer peer-token"));
    const SignedRequest sent{"GET", "/api/v1/federation/health", mesh.now, header_of(mesh.sent.back(), kNonceHeader), ""};
    LAPILLI_CHECK(verify_with_token("mesh-token", sent, header_of(mesh.sent.back(), kSignatureHeader)));
    LAPILLI_CHECK(client.vault_env(peer, "demo").error == std::optional<std::string>("legacy_monitor_only"));

    mesh.write_policy(R"({"p1":{"mode":"cr-v1","subject":"b/excubitor","audience":"b/excubitor"}})");
    mesh.sent.clear();
    LAPILLI_CHECK(client.vault_env(peer, "demo").ok);
    LAPILLI_CHECK_EQ(mesh.sent.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(mesh.sent[0].body,
                     std::string(R"({"audience":"b/excubitor","action":"vault","resource":"service:demo","client_id":"client","client_secret":"client-secret"})"));
    LAPILLI_CHECK_EQ(mesh.sent[1].body, std::string(R"({"service":"demo"})"));
    const SignedRequest proven{"POST", "/api/v1/federation/vault/env", mesh.now, header_of(mesh.sent[1], kNonceHeader), mesh.sent[1].body};
    LAPILLI_CHECK(verify_proof(test::kMeshPublicKey, proven, "b/excubitor", "cr-token", header_of(mesh.sent[1], kSignatureHeader)));
    LAPILLI_CHECK_EQ(header_of(mesh.sent[1], kSubjectHeader), std::string("a/excubitor"));

    // Eight seconds in all, Cernere's part included: who waits for the values gives up after ten.
    LAPILLI_CHECK_EQ(mesh.sent[1].timeout.count(), 8000LL);
    mesh.authority_takes = 4900;
    LAPILLI_CHECK(client.vault_env(peer, "demo").ok);
    LAPILLI_CHECK(mesh.sent[2].timeout.count() + mesh.sent[3].timeout.count() <= 8100LL);
    LAPILLI_CHECK_EQ(mesh.sent[3].timeout.count(), 3100LL);
    mesh.authority_takes = 0;

    mesh.peer = [](const http::ClientRequest&) { return test::MeshFixture::answer(403, R"({"error":"vault_not_granted"})"); };
    LAPILLI_CHECK(client.vault_env(peer, "demo").error == std::optional<std::string>("HTTP 403 vault_not_granted"));
    peer.base_url = "http://b.test";
    LAPILLI_CHECK(client.vault_env(peer, "demo").error == std::optional<std::string>("mesh_https_required"));
    peer.id = "p2";
    LAPILLI_CHECK(client.vault_env(peer, "demo").error == std::optional<std::string>("peer_auth_not_configured"));
}

LAPILLI_TEST("a site PC gets its values from the head office, or the last ones while that is away") {
    test::MeshFixture mesh;
    mesh.add_peer("hq");
    vault::SharedVault vault(mesh.dir.file("vault"));
    PeerCallResult answer{true, 200, Json{{"env", Json{{"B", "2"}, {"A", "1"}}}, {"missing", Json::array()}, {"visibility", Json{{"B", "shared"}}}}, std::nullopt};
    std::vector<std::string> told;
    vault::VaultSourceDeps deps;
    deps.peers = mesh.peers.get();
    deps.fetch = [&answer](const RemotePeer&, const std::string&) { return answer; };
    deps.now_ms = [&mesh] { return mesh.now; };
    deps.notify = [&told](const std::string& message) { told.push_back(message); };
    deps.log = [](const std::string&, int, const std::string&, const Json&) {};
    const auto resolve = [&](bool cache_allowed) {
        std::string out;
        const std::string error = error_of([&] {
            out = lapilli::json::stringify(vault::fetch_from_source(deps, vault, "demo", cache_allowed, "hq").env);
        });
        return error == "none" ? out : error;
    };
    const std::string both = R"({"B":"2","A":"1"})";
    LAPILLI_CHECK_EQ(resolve(true), both);
    LAPILLI_CHECK(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(mesh.dir.file("vault/vault.json")), 1u << 20).find("fetched_at") != std::string::npos);

    answer = {false, std::nullopt, nullptr, "fetch failed"};
    LAPILLI_CHECK_EQ(resolve(true), both);
    LAPILLI_CHECK_EQ(told.back(), std::string("[Excubitor Vault] demo: 本社 Vault に一時的に届かないため、最後に正常取得した控えで起動します"
                                              " (控えの取得 2026-01-02T00:00:10.000Z)"));
    LAPILLI_CHECK_EQ(resolve(false), std::string("vault_cache_fallback_disabled"));
    LAPILLI_CHECK_EQ(resolve(true), std::string("vault_authorization_unavailable"));

    // As a start asks: the values of a source elsewhere than on Linux, without those that each start makes anew.
    vault::PeerSource source;
    source.elsewhere = [&](const std::string& id, const std::string& code, bool allowed) { return vault::fetch_from_source(deps, vault, code, allowed, id).env; };
    vault::Vault own(mesh.dir.file("vault"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(vault::resolve_vault_env("demo", own, &source, true)), std::string("{}"));
    own.set_source_peer("hq");
    answer = {true, 200, Json{{"env", Json{{"A", "1"}, {"B", "2"}, {"C", "3"}, {"MY_RELAY_TOKEN", "4"}}}}, std::nullopt};
    LAPILLI_CHECK_EQ(lapilli::json::stringify(vault::resolve_vault_env("demo", own, &source, true, {"B"}, {"C"})), std::string(R"({"A":"1"})"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(vault::resolve_vault_env("cernere", own, &source, true)), std::string("{}"));
    own.set_source_peer(std::nullopt);

    // Bound to the service: another service's cache is not taken for it.
    answer = {true, 200, Json{{"env", Json{{"A", "1"}}}}, std::nullopt};
    LAPILLI_CHECK_EQ(resolve(true), std::string(R"({"A":"1"})"));
    answer = {false, 403, nullptr, "HTTP 403"};
    LAPILLI_CHECK_EQ(resolve(true), std::string("vault_authorization_revoked"));
    answer = {false, 503, nullptr, "HTTP 503"};
    LAPILLI_CHECK_EQ(resolve(true), std::string("vault_authorization_unavailable"));
    answer = {false, 404, nullptr, "HTTP 404"};
    LAPILLI_CHECK_EQ(resolve(true), std::string("{}"));
    answer = {true, 200, Json{{"env", Json{{"A", "1"}}}, {"missing", Json::array({"X"})}}, std::nullopt};
    LAPILLI_CHECK_EQ(resolve(true), std::string("service demo uses Vault values that are not set: X"));
    PeerPatch off;
    off.enabled = false;
    mesh.peers->update("hq", off);
    LAPILLI_CHECK_EQ(resolve(true), std::string("vault_source_not_authorized"));
    LAPILLI_CHECK_EQ(vault::classify_fetch_failure(std::nullopt, "peer_auth_not_configured"), std::string("revoked"));
    LAPILLI_CHECK_EQ(vault::classify_fetch_failure(429, std::nullopt), std::string("transient"));
    LAPILLI_CHECK_EQ(vault::classify_fetch_failure(400, std::nullopt), std::string("rejected"));
}

LAPILLI_TEST("the mesh token starts as the old common one") {
    test::MeshFixture mesh;
    const auto quiet = [](int, const std::string&, const Json&) {};
    LAPILLI_CHECK_EQ(secrets::load_or_create_mesh_token(mesh.env, "agent", quiet), std::string("agent"));
    LAPILLI_CHECK_EQ(secrets::load_or_create_mesh_token(mesh.env, "changed", quiet), std::string("agent"));
    mesh.dir.write("Excubitor/mesh.token", " rotated \n");
    LAPILLI_CHECK_EQ(secrets::load_or_create_mesh_token(mesh.env, "changed", quiet), std::string("rotated"));
    mesh.env.set("EXCUBITOR_MESH_TOKEN", "given");
    LAPILLI_CHECK_EQ(secrets::load_or_create_mesh_token(mesh.env, "changed", quiet), std::string("given"));
}
