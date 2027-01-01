// Domain: federation
#include "federation/mesh_client.hpp"

#include "common/json_fields.hpp"
#include "federation/mesh_proof.hpp"
#include "secrets/master_key.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <fstream>

namespace excubitor::federation {
namespace {

namespace http = lapilli::http;

/** fetch's own words. */
std::string fetch_message(const http::FetchError& error) {
    if (error.kind() == http::FetchErrorKind::timeout) return "The operation was aborted due to timeout";
    return std::string("fetch failed: ") + error.what();
}

} // namespace

std::string local_node_name(const env::Reader& env) {
    std::string name = lapilli::text::js_trim(env.get("EXCUBITOR_NODE_NAME").value_or(""));
    return name.empty() ? secrets::host_name() : name;
}

Json MeshClient::ask_authority(const MeshConfig& config, const std::string& endpoint, Json payload) const {
    payload["client_id"] = mesh_credential(*options_.env, config.client_id_env);
    payload["client_secret"] = mesh_credential(*options_.env, config.client_secret_env);
    http::ClientRequest request;
    request.method = "POST";
    request.url = endpoint;
    request.headers = {{"content-type", "application/json"}, {"accept", "application/json"}};
    request.body = lapilli::json::stringify(payload);
    request.redirect = http::RedirectMode::error;
    request.timeout = request.connect_timeout = std::chrono::seconds(5);
    request.max_body = 128u << 10;
    request.user_agent = "excubitor";
    const auto response = options_.fetch(request);
    // A 4xx is a verdict of its own kind and must not read as an outage.
    if (response.status >= 500 || response.status == 408 || response.status == 429) throw AuthorityUnavailable();
    if (!response.ok()) throw MeshError("authority_unavailable");
    auto answer = lapilli::json::try_parse(response.body);
    if (!answer || !answer->is_object()) throw MeshError("authority_unavailable");
    return std::move(*answer);
}

Json MeshClient::introspect(const MeshConfig& config, const std::string& token) const {
    Json answer;
    try {
        answer = ask_authority(config, config.introspection_url, Json{{"token", token}, {"audience", config.subject}});
    } catch (const http::FetchError&) {
        throw AuthorityUnavailable();
    }
    if (!fields::is_true(answer, "active") || !answer.contains("claims") || answer.size() != 2) throw MeshError("workload_inactive");
    return answer["claims"];
}

std::string MeshClient::issue_token(const MeshConfig& config, const std::string& audience, const std::string& action,
                                    const std::string& resource) const {
    constexpr std::size_t kMaxTokenLength = 32'768;
    const Json answer = ask_authority(config, config.token_url, Json{{"audience", audience}, {"action", action}, {"resource", resource}});
    const std::string token = fields::text_or_empty(answer, "access_token");
    if (token.empty() || token.size() > kMaxTokenLength || answer.size() != 1) throw MeshError("authority_unavailable");
    return token;
}

http::Headers MeshClient::request_headers(const RemotePeer& peer, const Call& call) const {
    const MeshPolicy policy = read_mesh_policy(*options_.env);
    if (!peer.enabled) throw MeshError("peer_auth_not_configured");
    const auto signed_now = [&] { return SignedRequest{call.method, call.path, options_.now_ms(), new_nonce(), call.body}; };
    http::Headers headers;
    if (policy.legacy_monitor(peer.id)) {
        if (call.action != "monitor" || !is_legacy_monitor_request(call.method, call.path)) throw MeshError("legacy_monitor_only");
        headers = token_headers(options_.mesh_token(), options_.node, signed_now());
        headers.emplace_back("authorization", "Bearer " + peer.token);
    } else {
        const PeerPolicy* own = policy.config ? policy.config->peer(peer.id) : nullptr;
        if (own == nullptr || own->mode != "cr-v1") throw MeshError("peer_auth_not_configured");
        const auto target = lapilli::url::parse(peer.base_url);
        if (!target || target->protocol != "https:" || !target->username.empty() || !target->password.empty() || !target->search.empty() || !target->hash.empty()) {
            throw MeshError("mesh_https_required");
        }
        const std::string token = issue_token(*policy.config, own->subject, call.action, call.resource == "node:self" ? "node:" + own->subject : call.resource);
        headers = proof_headers(mesh_private_key(*options_.env, *policy.config), policy.config->subject, own->subject, token, signed_now());
    }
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
        request.url = peer.base_url + call.path;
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
            result.error = "HTTP " + std::to_string(response.status) + (code ? " " + *code : "");
        }
    } catch (const http::FetchError& error) {
        result = {};
        result.error = fetch_message(error);
    } catch (const std::exception& error) {
        result = {};
        result.error = error.what();
    }
    return result;
}

MeshClient::Download MeshClient::bundle(const RemotePeer& peer, const std::string& repository, const std::string& destination) const {
    constexpr std::size_t kMaxErrorBytes = 64 * 1024;
    constexpr std::size_t kShownError = 300;
    Call call;
    call.path = "/api/v1/federation/git/bundle?" + lapilli::url::serialize_query({{"repo", repository}});
    call.action = "bundle";
    call.resource = "repository:" + repository;
    Download result;
    try {
        std::ofstream file;
        std::string refusal;
        http::ClientRequest request;
        request.url = peer.base_url + call.path;
        request.headers = request_headers(peer, call);
        request.redirect = http::RedirectMode::error;
        // A large repository comes whole.
        request.timeout = std::chrono::minutes(10);
        request.max_body = lapilli::unlimited;
        request.user_agent = "excubitor";
        request.on_head = [&](const http::ClientResponse& head) {
            result.status = head.status;
            if (!head.ok() || head.status == 204) return;
            file.open(lapilli::fs::from_utf8(destination), std::ios::binary | std::ios::trunc);
            if (!file) throw std::runtime_error("cannot write the bundle");
        };
        request.on_chunk = [&](std::string_view chunk) {
            if (file.is_open()) {
                file.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                if (!file) throw std::runtime_error("cannot write the bundle");
                return true;
            }
            refusal.append(chunk.substr(0, kMaxErrorBytes - std::min(kMaxErrorBytes, refusal.size())));
            return refusal.size() < kMaxErrorBytes;
        };
        const auto response = options_.fetch(request);
        result.ok = response.ok();
        result.up_to_date = response.status == 204;
        if (file.is_open()) {
            file.close();
            if (!file) throw std::runtime_error("cannot write the bundle");
        } else if (!result.ok) {
            result.error = lapilli::text::js_trim("HTTP " + std::to_string(response.status) + " " + lapilli::text::js_slice(refusal, 0, kShownError));
        }
    } catch (const http::FetchError& error) {
        result = {};
        result.error = fetch_message(error);
    } catch (const std::exception& error) {
        result = {};
        result.error = error.what();
    }
    return result;
}

PeerCallResult MeshClient::health(const RemotePeer& peer, std::chrono::milliseconds timeout) const {
    Call request;
    request.path = "/api/v1/federation/health";
    request.timeout = timeout;
    return call(peer, request);
}

PeerCallResult MeshClient::vault_env(const RemotePeer& peer, const std::string& service) const {
    Call request;
    request.method = "POST";
    request.path = "/api/v1/federation/vault/env";
    request.action = "vault";
    request.resource = "service:" + service;
    request.body = lapilli::json::stringify(Json{{"service", service}});
    // The services that wait for this give up after ten seconds; the saved values must reach them before that.
    request.timeout = std::chrono::seconds(8);
    request.grant_in_timeout = true;
    return call(peer, request);
}

} // namespace excubitor::federation
