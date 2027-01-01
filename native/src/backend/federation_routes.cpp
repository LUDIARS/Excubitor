// Domain: http-api
#include "backend/federation_routes.hpp"

#include "backend/catalog_state.hpp"
#include "common/body_reader.hpp"
#include "common/json_fields.hpp"
#include "federation/mesh_policy.hpp"
#include "federation/mesh_view.hpp"

#include <lapilli/url.hpp>

#include <map>

namespace excubitor::backend {
namespace {

using federation::PeerPatch;
using lapilli::Json;

LocalResponse not_found() { return json_response(Json{{"error", "not_found"}}, 404); }

LocalResponse invalid(const fields::BodyReader& body) {
    return json_response(Json{{"error", "invalid_body"}, {"detail", body.flatten()}}, 400);
}

/** CreatePeerSchema, or UpdatePeerSchema when `partial`. */
PeerPatch read_peer(fields::BodyReader& body, bool partial) {
    PeerPatch patch;
    const auto text = [&body, partial](const char* key) { return partial ? body.optional_text(key, {.min = 1}) : body.text(key, {.min = 1}); };
    patch.name = text("name");
    patch.base_url = partial ? body.optional_text("base_url") : body.text("base_url");
    if (patch.base_url && !lapilli::url::parse(*patch.base_url)) body.field_error("base_url", "Invalid url");
    patch.token = text("token");
    patch.cf_access_id = body.optional_text("cf_access_id");
    patch.cf_access_secret = body.optional_text("cf_access_secret");
    patch.enabled = body.optional_boolean("enabled");
    return patch;
}

LocalResponse peer_exists(const federation::PeerExists& error) { return json_response(Json{{"error", "peer_exists"}, {"message", error.what()}}, 409); }

void add_peer_routes(ApiRouter& router, const FederationRoutesDeps& deps) {
    router.add("GET", "/api/v1/peers", [deps](const ApiRequest&) {
        Json peers = Json::array();
        for (const auto& peer : deps.peers->list()) peers.push_back(peer.view());
        return json_response(Json{{"peers", std::move(peers)}});
    });
    router.add("POST", "/api/v1/peers/:id/test", [deps](const ApiRequest& request) {
        const auto peer = deps.peers->get(request.param("id"));
        if (!peer) return not_found();
        const auto outcome = deps.mesh->probe(*peer);
        Json out = Json::object();
        out["ok"] = outcome.ok;
        out["status"] = fields::or_null(outcome.http_status);
        out["link"] = outcome.status;
        out["latency_ms"] = fields::or_null(outcome.latency_ms);
        out["error"] = fields::or_null(outcome.error);
        out["node"] = outcome.payload ? (*outcome.payload)["node"] : Json(nullptr);
        return json_response(out);
    });
    if (!deps.may_write) return;
    router.add("POST", "/api/v1/peers", [deps](const ApiRequest& request) {
        fields::BodyReader body(request.json_or_empty());
        const PeerPatch given = read_peer(body, false);
        if (!body.ok()) return invalid(body);
        try {
            const auto peer = deps.peers->create(deps.new_id(), given);
            deps.log(30, "peer added", Json{{"id", peer.id}, {"name", peer.name}, {"base_url", peer.base_url}});
            return json_response(Json{{"ok", true}, {"peer", peer.view()}}, 201);
        } catch (const federation::PeerExists& error) {
            return peer_exists(error);
        }
    });
    router.add("PATCH", "/api/v1/peers/:id", [deps](const ApiRequest& request) {
        fields::BodyReader body(request.json_or_empty());
        const PeerPatch patch = read_peer(body, true);
        if (!body.ok()) return invalid(body);
        try {
            const auto peer = deps.peers->update(request.param("id"), patch);
            return peer ? json_response(Json{{"ok", true}, {"peer", peer->view()}}) : not_found();
        } catch (const federation::PeerExists& error) {
            return peer_exists(error);
        }
    });
    router.add("DELETE", "/api/v1/peers/:id", [deps](const ApiRequest& request) {
        return deps.peers->remove(request.param("id")) ? json_response(Json{{"ok", true}}) : not_found();
    });
}

LocalResponse self(const FederationRoutesDeps& deps) {
    const auto listener = deps.listener();
    Json urls = Json::array();
    for (const auto& address : listener.listening) urls.push_back((listener.tls ? "https://" : "http://") + address);
    Json out = Json::object();
    out["node"] = deps.node;
    // Loopback reaches other users of this machine too: the token itself is shown by this command only.
    out["token_command"] = "ex-native agent-token mesh";
    out["listener"] = listener.json();
    out["mesh_base_urls"] = std::move(urls);
    out["mesh_auth"] = federation::describe_mesh_auth(*deps.env);
    return json_response(out);
}

LocalResponse services(const FederationRoutesDeps& deps) {
    Json local = Json::object();
    local["peer_id"] = nullptr;
    local["name"] = deps.node;
    local["base_url"] = nullptr;
    local["ok"] = true;
    local["error"] = nullptr;
    const Json snapshot = deps.database->with([&deps](db::Database& database) { return federation::node_snapshot(database, deps.node); });
    for (const auto& [key, value] : snapshot.items()) local[key] = value;
    std::map<std::string, std::string> urls;
    for (const auto& peer : deps.peers->list()) urls[peer.id] = peer.base_url;
    const long long stale_after = deps.mesh->settings().stale_after_ms;
    Json peers = Json::array();
    for (const auto& state : deps.mesh->peer_states()) peers.push_back(federation::legacy_node_view(state, urls[state.peer_id], deps.now_ms(), stale_after));
    return json_response(Json{{"local", std::move(local)}, {"peers", std::move(peers)}});
}

LocalResponse put_coverage(const FederationRoutesDeps& deps, const ApiRequest& request) {
    const std::string code = request.param("code");
    if (find_service(*deps.catalog->get(), code) == nullptr) return not_found();
    const Json document = request.json_or_empty();
    fields::BodyReader body(document);
    // null: back to what the catalog says.
    const bool reset = document.is_object() && document.contains("covered") && document["covered"].is_null();
    const std::optional<bool> covered = reset ? std::nullopt : body.boolean("covered");
    if (!body.ok()) return invalid(body);
    deps.database->with([&](db::Database& database) {
        federation::set_coverage_pref(database, code, covered);
        return true;
    });
    deps.log(30, "federation coverage override updated", Json{{"code", code}, {"covered", fields::or_null(covered)}});
    return json_response(Json{{"ok", true}, {"code", code}, {"covered", fields::or_null(covered)}});
}

} // namespace

void add_federation_routes(ApiRouter& router, const FederationRoutesDeps& deps) {
    const auto for_peers = [mesh = deps.mesh](const ApiRequest& request) {
        auto answer = mesh->peer_route(request.http);
        return answer ? std::move(*answer) : not_found();
    };
    router.add("GET", "/api/v1/federation/health", for_peers);
    router.add("GET", "/api/v1/federation/node", for_peers);
    router.add("POST", "/api/v1/federation/vault/env", for_peers);
    router.add("POST", "/api/v1/federation/operations", for_peers);
    router.add("POST", "/api/v1/federation/operations/:action", for_peers);
    router.add("GET", "/api/v1/federation/operations/:id", for_peers);
    router.add("GET", "/api/v1/federation/operations/revisor-build/:id", for_peers);
    router.add("GET", "/api/v1/federation/git/bundle", for_peers);
    router.add("GET", "/api/v1/federation/self", [deps](const ApiRequest&) { return self(deps); });
    router.add("GET", "/api/v1/federation/mesh", [deps](const ApiRequest&) {
        return json_response(federation::mesh_view(deps.mesh->payload(), deps.mesh->peer_states(), deps.now_ms(), deps.mesh->settings().stale_after_ms));
    });
    router.add("GET", "/api/v1/federation/coverage", [deps](const ApiRequest&) {
        const Json payload = deps.mesh->payload();
        return json_response(Json{{"node", payload["node"]}, {"scan", payload["scan"]}, {"services", payload["services"]}});
    });
    if (deps.may_write) {
        router.add("PUT", "/api/v1/federation/coverage/:code", [deps](const ApiRequest& request) { return put_coverage(deps, request); });
    }
    router.add("GET", "/api/v1/federation/services", [deps](const ApiRequest&) { return services(deps); });
    add_peer_routes(router, deps);
    router.add("GET", "/api/v1/overview", [mesh = deps.mesh](const ApiRequest&) {
        const auto overview = mesh->overview();
        return overview ? json_response(*overview) : json_response(Json{{"error", "snapshot_pending"}}, 503);
    });
}

} // namespace excubitor::backend
