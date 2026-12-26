// Domain: federation
// @spec federation-mesh — 
#include "operations/reauthorize.hpp"

#include "common/body_reader.hpp"
#include "common/json_fields.hpp"
#include "federation/mesh_policy.hpp"
#include "federation/mesh_proof.hpp"

#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

namespace excubitor::operations {
namespace {

using federation::MeshPolicy;

/** The new token's headers as a request, the way the peer's own requests are checked. */
std::optional<backend::HeaderList> answered_headers(const Json& answer) {
    constexpr std::size_t kMaxHeader = 33'000;
    const Json* headers = fields::member(answer, "headers");
    if (headers == nullptr || !headers->is_object() || answer.size() != 1) return std::nullopt;
    backend::HeaderList out;
    for (const auto& item : headers->items()) {
        if (!item.value().is_string()) return std::nullopt;
        std::string value = item.value().get<std::string>();
        if (lapilli::text::js_length(value) > kMaxHeader) return std::nullopt;
        out.emplace_back(item.key(), std::move(value));
    }
    return out;
}

} // namespace

federation::SignedRequest execution_target(const ApprovedScope& approved) {
    federation::SignedRequest target;
    target.method = "POST";
    target.path = "/api/v1/federation/operations/" + lapilli::url::encode_uri_component(approved.operation_id) + "/execute";
    target.body = lapilli::json::stringify(
        Json::array({"excubitor-execute-v1", approved.operation_id, approved.scope.action, approved.scope.resource, approved.request_digest}));
    return target;
}

Denial reauthorize_queued(const Record& operation, const ReauthorizeDeps& deps) {
    const auto digest = fields::text(operation.meta, kRequestDigestMeta);
    if (!operation.requester_peer_id || operation.requester_peer_id->empty() || !digest) return "reauthorization_scope_unknown";
    const auto peer = deps.peers->get(*operation.requester_peer_id);
    if (!peer || !peer->enabled) return "requester_peer_not_registered";
    MeshPolicy policy;
    try {
        policy = federation::read_mesh_policy(*deps.env);
    } catch (const std::exception&) {
        return "mesh_security_unavailable";
    }
    if (!policy.config) return "mesh_security_unavailable";

    const Scope scope = scope_of(operation.target, operation.action);
    if (const auto approval = fields::text(operation.meta, kSiteApprovalMeta)) {
        const auto* known = policy.config->peer(peer->id);
        if (known == nullptr || !known->link || !deps.renew) return "requester_peer_not_registered";
        return deps.renew(*known->link, {*approval, scope, *digest});
    }
    const ApprovedScope approved{operation.id, scope, *digest};
    federation::MeshClient::Call ask;
    ask.method = "POST";
    ask.path = kReauthorizePath;
    ask.body = lapilli::json::stringify(Json{{"operation_id", approved.operation_id},
                                             {"action", approved.scope.action},
                                             {"resource", approved.scope.resource},
                                             {"request_digest", approved.request_digest}});
    ask.timeout = std::chrono::seconds(15);
    const auto response = deps.client->call(*peer, ask);
    if (!response.ok) return "requester_refused: " + response.error.value_or("unreachable");
    const auto headers = answered_headers(response.data);
    if (!headers) return "requester_response_invalid";
    backend::LocalRequest execution;
    execution.headers = *headers;
    if (execution.header(federation::kModeHeader) != "cr-v1") return "requester_response_invalid";

    const auto result = deps.auth->authenticate_execution(execution, execution_target(approved), *policy.config, *peer);
    if (const auto* refusal = std::get_if<federation::Refusal>(&result)) return "reauthorization_rejected: " + refusal->error;
    const auto& caller = std::get<federation::Caller>(result);
    return caller.permits(approved.scope.action, approved.scope.resource, deps.now_ms()) ? Denial{} : Denial("operation_grant_revoked");
}

Json issue_execution_headers(const std::string& peer_id, const ApprovedScope& approved, const ReauthorizeDeps& deps) {
    const MeshPolicy policy = federation::read_mesh_policy(*deps.env);
    if (!policy.config) throw federation::MeshError("mesh_security_unavailable");
    const auto& config = *policy.config;
    const auto* peer = config.peer(peer_id);
    if (peer == nullptr || peer->mode != "cr-v1") throw federation::MeshError("peer_auth_not_configured");
    const std::string token = deps.client->issue_token(config, peer->subject, approved.scope.action, approved.scope.resource);
    federation::SignedRequest target = execution_target(approved);
    target.timestamp = deps.now_ms();
    target.nonce = federation::new_nonce();
    Json out = Json::object();
    for (const auto& [name, value] : federation::proof_headers(federation::mesh_private_key(*deps.env, config), config.subject, peer->subject, token, target)) {
        out[name] = value;
    }
    return out;
}

std::optional<ApprovedScope> parse_reauthorization(const Json& document) {
    fields::BodyReader body(document);
    const auto id = body.text("operation_id", {.min = 1, .max = 100});
    const auto action = body.text("action", {.min = 1, .max = 100});
    const auto resource = body.text("resource", {.min = 1, .max = 400});
    const auto digest = body.text("request_digest");
    body.strict({"operation_id", "action", "resource", "request_digest"});
    if (!body.ok() || !is_sha256(*digest)) return std::nullopt;
    return ApprovedScope{*id, {*action, *resource}, *digest};
}

} // namespace excubitor::operations
