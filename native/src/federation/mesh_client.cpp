// Domain: federation
#include "federation/mesh_client.hpp"

#include "common/json_fields.hpp"
#include "federation/mesh_proof.hpp"
#include "secrets/master_key.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>

namespace excubitor::federation {
namespace {

namespace http = lapilli::http;

} // namespace

std::string local_node_name(const env::Reader& env) {
    std::string name = lapilli::text::js_trim(env.get("EXCUBITOR_NODE_NAME").value_or(""));
    return name.empty() ? secrets::host_name() : name;
}

bool is_monitoring_url(const std::string& base_url) {
    const auto target = lapilli::url::parse(base_url);
    return target && target->protocol == "https:" && target->username.empty() && target->password.empty()
        && target->search.empty() && target->hash.empty() && (target->pathname.empty() || target->pathname == "/");
}

http::Headers MeshClient::request_headers(const RemotePeer& peer, const Call& call) const {
    if (call.action != "monitor" || !is_legacy_monitor_request(call.method, call.path) || !call.body.empty()) {
        throw MeshError("monitor_only");
    }
    if (!is_monitoring_url(peer.base_url)) {
        throw MeshError("mesh_https_required");
    }
    const MeshPolicy policy = read_mesh_policy(*options_.env);
    if (!peer.enabled || !policy.config || !policy.legacy_monitor(peer.id)) throw MeshError("peer_auth_not_configured");
    const auto signed_now = [&] { return SignedRequest{call.method, call.path, options_.now_ms(), new_nonce(), call.body}; };
    http::Headers headers;
    const std::string token = options_.mesh_token();
    if (token.empty() || peer.token.empty()) throw MeshError("peer_auth_not_configured");
    headers = token_headers(token, options_.node, signed_now());
    headers.emplace_back("authorization", "Bearer " + peer.token);
    if (peer.cf_access_id && !peer.cf_access_id->empty() && peer.cf_access_secret && !peer.cf_access_secret->empty()) {
        headers.emplace_back("CF-Access-Client-Id", *peer.cf_access_id);
        headers.emplace_back("CF-Access-Client-Secret", *peer.cf_access_secret);
    }
    if (!call.body.empty()) headers.emplace_back("content-type", "application/json");
    return headers;
}

PeerCallResult MeshClient::call(const RemotePeer& peer, const Call& call) const {
    PeerCallResult result;
    try {
        http::ClientRequest request;
        request.method = call.method;
        request.url = peer.base_url + (peer.base_url.ends_with("/") ? call.path.substr(1) : call.path);
        const long long started = options_.now_ms();
        request.headers = request_headers(peer, call);
        request.body = call.body;
        request.redirect = http::RedirectMode::error;
        // Cernere has five seconds of its own, so something of the eight is always left.
        const std::chrono::milliseconds spent(call.grant_in_timeout ? std::max(0LL, options_.now_ms() - started) : 0LL);
        request.timeout = request.connect_timeout = std::max(call.timeout - spent, std::chrono::milliseconds(1));
        request.max_body = call.max_body;
        request.cancel = call.cancel;
        request.user_agent = "excubitor";
        if (call.authorized) call.authorized();
        const auto response = options_.fetch(request);
        result.status = response.status;
        // A proxy's error page is no JSON: the status says enough.
        result.data = lapilli::json::try_parse(response.body).value_or(Json(nullptr));
        result.ok = response.ok();
        if (!result.ok) {
            const auto code = fields::text(result.data, "error");
            if (response.status == 403 && code == "peer_not_registered") {
                result.refusal = PeerRefusal::unregistered;
            } else if ((response.status >= 400 && response.status < 500) ||
                       (response.status == 503 && (code == "mesh_security_unavailable" ||
                        code == "credential_exchange_disabled" || code == "authority_unavailable"))) {
                result.refusal = PeerRefusal::unauthorized;
            }
            result.error = result.denied() ? "peer_denied" : "peer_http_error";
            result.data = nullptr;
        }
    } catch (const MeshError&) {
        return {.error = "peer_auth_not_configured", .refusal = PeerRefusal::unauthorized};
    } catch (const http::FetchError&) {
        return {.error = "peer_unreachable"};
    } catch (const std::exception&) {
        return {.error = "monitoring_unavailable", .refusal = PeerRefusal::unauthorized};
    }
    return result;
}

PeerCallResult MeshClient::health(const RemotePeer& peer, std::chrono::milliseconds timeout) const {
    Call request;
    request.path = "/api/v1/federation/health";
    request.timeout = timeout;
    return call(peer, request);
}

} // namespace excubitor::federation
