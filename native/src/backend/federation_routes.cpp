// Domain: http-api
#include "backend/federation_routes.hpp"

#include "common/json_fields.hpp"
#include "federation/mesh_policy.hpp"
#include "federation/mesh_view.hpp"

#include <map>

namespace excubitor::backend {
namespace {

using lapilli::Json;

LocalResponse not_found() { return json_response(Json{{"error", "not_found"}}, 404); }

void add_peer_routes(ApiRouter& router, const FederationRoutesDeps& deps) {
    router.add("GET", "/api/v1/peers", [deps](const ApiRequest&) {
        Json peers = Json::array();
        for (const auto& peer : deps.mesh->monitoring_peers()) peers.push_back(peer.view());
        return json_response(Json{{"peers", std::move(peers)}});
    });
    router.add("POST", "/api/v1/peers/:id/test", [deps](const ApiRequest& request) {
        const auto outcome = deps.mesh->probe(request.param("id"));
        Json out = Json::object();
        out["ok"] = outcome.ok;
        out["status"] = fields::or_null(outcome.http_status);
        out["link"] = outcome.status;
        out["latency_ms"] = fields::or_null(outcome.latency_ms);
        out["error"] = fields::or_null(outcome.error);
        out["node"] = outcome.payload ? (*outcome.payload)["node"] : Json(nullptr);
        return json_response(out);
    });
}

LocalResponse self(const FederationRoutesDeps& deps) {
    const auto listener = deps.listener();
    Json urls = Json::array();
    for (const auto& address : listener.listening) urls.push_back((listener.tls ? "https://" : "http://") + address);
    Json out = Json::object();
    out["node"] = deps.node;
    // Loopback reaches other users of this machine too: the token itself is shown by this command only.
    out["token_command"] = nullptr;
    out["listener"] = listener.json();
    out["mesh_base_urls"] = std::move(urls);
    out["mesh_auth"] = deps.mesh->auth_status();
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
    for (const auto& peer : deps.mesh->monitoring_peers()) urls[peer.id] = peer.base_url;
    const long long stale_after = deps.mesh->settings().stale_after_ms;
    Json peers = Json::array();
    for (const auto& state : deps.mesh->peer_states()) peers.push_back(federation::legacy_node_view(state, urls[state.peer_id], deps.now_ms(), stale_after));
    return json_response(Json{{"local", std::move(local)}, {"peers", std::move(peers)}});
}

} // namespace

void add_federation_routes(ApiRouter& router, const FederationRoutesDeps& deps) {
    const auto for_peers = [mesh = deps.mesh](const ApiRequest& request) {
        auto answer = mesh->peer_route(request.http);
        return answer ? std::move(*answer) : not_found();
    };
    router.add("GET", "/api/v1/federation/health", for_peers);
    router.add("GET", "/api/v1/federation/node", for_peers);
    router.add("GET", "/api/v1/federation/self", [deps](const ApiRequest&) { return self(deps); });
    router.add("GET", "/api/v1/federation/mesh", [deps](const ApiRequest&) {
        const auto local = deps.mesh->local_payload_view();
        if (local.payload.is_null()) return json_response(Json{{"error", "snapshot_pending"}}, 503);
        return json_response(federation::mesh_view(local.payload, deps.mesh->peer_states(), local.sampled_at,
                                                  deps.mesh->settings().stale_after_ms, local.observation));
    });
    router.add("GET", "/api/v1/federation/coverage", [deps](const ApiRequest&) {
        const auto local = deps.mesh->local_payload_view();
        if (local.payload.is_null()) return json_response(Json{{"error", "snapshot_pending"}}, 503);
        return json_response(federation::local_coverage_view(local.payload, local.observation.stale));
    });
    router.add("GET", "/api/v1/federation/services", [deps](const ApiRequest&) { return services(deps); });
    add_peer_routes(router, deps);
    router.add("GET", "/api/v1/overview", [mesh = deps.mesh](const ApiRequest&) {
        const auto overview = mesh->overview();
        return overview ? json_response(*overview) : json_response(Json{{"error", "snapshot_pending"}}, 503);
    });
}

} // namespace excubitor::backend
