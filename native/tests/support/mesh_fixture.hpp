// Domain: federation
// A node "a/excubitor" that knows the peer "p1" (workload "b/excubitor"), with a Cernere of its own making:
// token requests answer "cr-token", introspection answers the claims set here.
#pragma once

#include "db/excubitor_schema.hpp"
#include "federation/mesh_client.hpp"
#include "support/test_support.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <string>
#include <vector>

namespace excubitor::test {

/** The Ed25519 key made of the bytes 0..31: worthless, and the same in Node when the expected values were taken. */
inline std::string mesh_private_key() {
    const std::string label = std::string("PRIVATE") + " KEY-----\n";
    return "-----BEGIN " + label + "MC4CAQAwBQYDK2VwBCIEIAABAgMEBQYHCAkKCwwNDg8QERITFBUWFxgZGhscHR4f\n-----END " + label;
}
inline const char* const kMeshPublicKey =
    "-----BEGIN PUBLIC KEY-----\nMCowBQYDK2VwAyEAA6EHv/POEL4dcN0Y50vAmWfk1jCbpQ1fHdyGZBJVMbg=\n-----END PUBLIC KEY-----\n";

struct MeshFixture {
    TempDir dir;
    FakeEnv env;
    std::unique_ptr<db::SharedDatabase> database;
    std::unique_ptr<federation::PeerStore> peers;
    std::vector<lapilli::http::ClientRequest> sent;
    /** What the peer answers. */
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> peer = [](const lapilli::http::ClientRequest&) {
        return answer(200, "{}");
    };
    lapilli::Json claims;
    long long now = 1767312010000;
    /** How long Cernere takes to give a token. */
    long long authority_takes = 0;

    MeshFixture() {
        env.set("APPDATA", dir.str());
        env.set("EXCUBITOR_CONFIG_PATH", dir.file("config.enc"));
        env.set("EXCUBITOR_MASTER_KEY", "test-master-key");
        env.set("EXCUBITOR_NODE_NAME", "本社");
        env.set("MESH_ID", "client");
        env.set("MESH_SECRET", "client-secret");
        env.set("MESH_KEY", mesh_private_key());
        {
            db::Database created(dir.file("excubitor.sqlite"), true);
            db::ensure_excubitor_schema(created);
        }
        database = std::make_unique<db::SharedDatabase>(dir.file("excubitor.sqlite"));
        peers = std::make_unique<federation::PeerStore>(*database, env);
    }

    static lapilli::http::ClientResponse answer(int status, std::string body) {
        lapilli::http::ClientResponse response;
        response.status = status;
        response.body = std::move(body);
        return response;
    }

    /** The administrator's file; `policies` is its "peers". */
    void write_policy(const std::string& policies) {
        dir.write("mesh.json", R"({"version":1,"local":{"subject":"a/excubitor","clientIdEnv":"MESH_ID","clientSecretEnv":"MESH_SECRET","privateKeyEnv":"MESH_KEY"},)"
                               R"("authority":{"tokenUrl":"https://cr.test/token","introspectionUrl":"https://cr.test/introspect"},"peers":)" + policies + "}");
        env.set("EXCUBITOR_MESH_SECURITY_FILE", dir.file("mesh.json"));
    }
    void migrate() {
        dir.write("Excubitor/mesh-legacy-monitor.json", R"({"version":1,"mode":"legacy-monitor","enabled_at":"2026-01-01T00:00:00.000Z","reason":"移行中"})");
    }

    federation::RemotePeer add_peer(const std::string& id, const std::string& token = "peer-token", const std::string& url = "https://b.test/") {
        federation::PeerPatch given;
        given.name = "支社" + id;
        given.base_url = url;
        given.token = token;
        return peers->create(id, given);
    }

    federation::MeshClient client() {
        return federation::MeshClient({&env, "本社", [] { return std::string("mesh-token"); }, [this] { return now; },
                                       [this](const lapilli::http::ClientRequest& request) {
                                           sent.push_back(request);
                                           if (request.url == "https://cr.test/token") {
                                               now += authority_takes;
                                               return answer(200, R"({"access_token":"cr-token"})");
                                           }
                                           if (request.url == "https://cr.test/introspect") {
                                               return answer(200, lapilli::json::stringify(lapilli::Json{{"active", true}, {"claims", claims}}));
                                           }
                                           return peer(request);
                                       }});
    }
};

/** Claims for "b/excubitor" calling "a/excubitor", good for the fixture's time. */
inline lapilli::Json mesh_claims(const lapilli::Json& grants, const std::string& public_key = kMeshPublicKey) {
    lapilli::Json claims = lapilli::Json::object();
    claims["kind"] = "workload";
    claims["sub"] = "b/excubitor";
    claims["aud"] = "a/excubitor";
    claims["iat"] = "2026-01-02T00:00:00.000Z";
    claims["exp"] = "2026-01-02T00:01:00.000Z";
    claims["jti"] = "jti-1";
    claims["cnf"] = lapilli::Json{{"public_key", public_key}};
    claims["grants"] = grants;
    return claims;
}

} // namespace excubitor::test
