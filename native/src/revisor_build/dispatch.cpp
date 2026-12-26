// Domain: federation
// @spec Revisor の OS 別ビルド依頼
#include "revisor_build/dispatch.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "revisor_build/exchange.hpp"
#include "revisor_build/executor.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/url.hpp>

#include <algorithm>

namespace excubitor::revisor_build {
namespace {

using federation::MeshClient;
using federation::PeerCallResult;
using federation::RemotePeer;

Json reply(const char* status, const std::optional<std::string>& reason = std::nullopt, const std::string& operation_id = {}) {
    Json out = Json::object();
    out["status"] = status;
    if (reason) out["reason"] = *reason;
    if (!operation_id.empty()) out["operationId"] = operation_id;
    return out;
}

/** ReceiptResponse: the operation, when the peer's answer is about `operation_id`. */
const Json* operation_in(const Json& answer, const std::string& operation_id) {
    static const std::vector<std::string> kStates{"queued", "running", "failed", "succeeded"};
    const Json* operation = fields::member(answer, "operation");
    if (operation == nullptr || !operation->is_object() || fields::text(*operation, "id") != operation_id) return nullptr;
    const std::string status = fields::text_or_empty(*operation, "status");
    const auto error = operation->find("error");
    const bool good = fields::text(*operation, "action") == operations::kBuildAction && std::find(kStates.begin(), kStates.end(), status) != kStates.end() &&
                      error != operation->end() && (error->is_null() || error->is_string());
    return good ? operation : nullptr;
}

class Dispatch {
public:
    Dispatch(const DispatchInput& input, const DispatchDeps& deps)
        : input_(input), deps_(deps), operation_id_(operation_id_of(input.request_id)),
          raw_(read_build_json(node_path::join(node_path::join(input.exchange, "requests"), input.request_id + ".json"), kMaxRequestBytes)),
          request_(parse_build_request(raw_)), digest_(digest_of(raw_)) {}

    Json run() {
        if (request_.id != input_.request_id) return reply("failed", "request_identity_conflict");
        auto receipt = read_receipt(input_.exchange, request_.id);
        if (!receipt) {
            if (const auto refused = refusal_to_send(request_, deps_.now_ms(), input_.peer_id && !input_.peer_id->empty())) return reply("failed", *refused);
            if (input_.reconcile_only) return reply("failed", "request_not_dispatched");
            const auto peer = usable(*input_.peer_id);
            if (!peer) return reply("failed", "macos_peer_unavailable", operation_id_);
            if (auto answered = submit(*peer)) return std::move(*answered);
            // Someone else sent it in between.
            receipt = read_receipt(input_.exchange, request_.id);
            if (!receipt) return reply("failed", "request_not_dispatched");
        }
        if (receipt->digest != digest_) return reply("failed", "request_identity_conflict");
        const auto peer = usable(receipt->peer_id);
        if (!peer) return reply("unknown", expired() ? "expired_result_unknown" : "macos_peer_unavailable", operation_id_);
        return reconcile(*peer);
    }

private:
    [[nodiscard]] bool expired() const { return request_.expires_at <= deps_.now_ms(); }
    [[nodiscard]] std::optional<RemotePeer> usable(const std::string& id) const {
        auto peer = deps_.peers->get(id);
        return peer && peer->enabled ? peer : std::nullopt;
    }

    /** nullopt when the request is already someone's. */
    std::optional<Json> submit(const RemotePeer& peer) const {
        if (request_.issued_at > deps_.now_ms()) return reply("failed", "request_not_yet_valid");
        const operations::Scope scope = operations::scope_of({false, operations::kBuildService}, operations::kBuildAction);
        MeshClient::Call call;
        call.method = "POST";
        call.path = kBuildPath;
        call.action = scope.action;
        call.resource = scope.resource;
        call.body = lapilli::json::stringify(read_outbox(input_.exchange, request_, raw_, digest_));
        call.timeout = std::chrono::minutes(1);
        call.max_body = 64 * 1024;
        if (call.body.size() > kMaxBodyBytes) return reply("failed", "build_payload_too_large");
        if (expired()) return reply("failed", "request_expired");
        if (!claim_dispatch(input_.exchange, request_.id, {peer.id, digest_})) return std::nullopt;
        deps_.approvals->record(peer.id, {operation_id_, scope, lapilli::crypto::sha256_hex(call.body)}, deps_.now_ms());
        const auto linked = deps_.request_linked ? deps_.request_linked(peer, operation_id_, call.body) : std::nullopt;
        const PeerCallResult answer = linked ? *linked : deps_.call(peer, call);
        if (answer.ok && operation_in(answer.data, operation_id_) != nullptr) return reply("accepted", std::nullopt, operation_id_);
        if (answer.status && *answer.status >= 400 && *answer.status < 500) return reply("failed", answer.error.value_or(""), operation_id_);
        return reply("unknown", answer.error.value_or("invalid_build_receipt"), operation_id_);
    }

    [[nodiscard]] Json reconcile(const RemotePeer& peer) const {
        const auto unknown = [this](const std::string& reason) { return reply("unknown", expired() ? "expired_result_unknown" : reason, operation_id_); };
        MeshClient::Call call;
        call.path = std::string(kBuildPath) + "/" + lapilli::url::encode_uri_component(operation_id_);
        call.timeout = std::chrono::minutes(1);
        call.max_body = kMaxResultBodyBytes;
        const auto linked = deps_.read_linked ? deps_.read_linked(peer, operation_id_) : std::nullopt;
        const PeerCallResult answer = linked ? *linked : deps_.call(peer, call);
        const Json* operation = answer.ok ? operation_in(answer.data, operation_id_) : nullptr;
        if (operation == nullptr) return unknown(answer.error.value_or("invalid_build_receipt"));
        const std::string status = fields::text_or_empty(*operation, "status");
        const std::string error = fields::text_or_empty(*operation, "error");
        const bool interrupted = status == "failed" && error.starts_with("interrupted:");
        const Json* artifact = fields::member(answer.data, "artifact");
        if (status == "failed" && !interrupted) {
            Json failed = reply("failed", error, operation_id_);
            if ((*operation)["error"].is_null()) failed["reason"] = nullptr;
            return failed;
        }
        if (interrupted && artifact == nullptr) return unknown("build_execution_interrupted");
        if (status != "succeeded" && !interrupted) return expired() ? unknown("") : reply("pending", std::nullopt, operation_id_);
        const Json* result = artifact == nullptr ? nullptr : fields::member(*artifact, "result");
        const auto log = artifact == nullptr ? std::nullopt : fields::text(*artifact, "log");
        if (result == nullptr || !log || !belongs_to(*result, request_, digest_)) return reply("rejected", "build_result_identity_mismatch", operation_id_);
        return hand_over(*result, *log);
    }

    [[nodiscard]] Json hand_over(const Json& result, const std::string& log) const {
        const auto folder = private_directory(node_path::join(input_.exchange, "inbox"));
        write_new_file(folder->file("result.json"), lapilli::json::stringify(result));
        write_new_file(folder->file("build.log"), decode_bytes(log, kMaxLogBytes));
        const Json verdict = deps_.ingest(input_.revisor, input_.exchange, folder->path());
        const auto classification = fields::text(verdict, "classification");
        if (!classification) throw BuildShapeError("invalid_build_verdict");
        Json out = reply(*classification == "invalid" || *classification == "rejected" ? "rejected" : "ingested", std::nullopt, operation_id_);
        out["verdict"] = verdict;
        return out;
    }

    const DispatchInput& input_;
    const DispatchDeps& deps_;
    std::string operation_id_;
    Json raw_;
    BuildRequest request_;
    std::string digest_;
};

} // namespace

std::optional<DispatchInput> dispatch_input(const env::Reader& env, const Json& catalog, const std::string& request_id) {
    const std::string exchange = env.get("EXCUBITOR_REVISOR_BUILD_EXCHANGE").value_or("");
    if (exchange.empty() || !node_path::is_absolute(exchange)) return std::nullopt;
    return DispatchInput{request_id, exchange, revisor_root(catalog), env.get("EXCUBITOR_REVISOR_BUILD_MACOS_PEER")};
}

Json dispatch_build(const DispatchInput& input, const DispatchDeps& deps) { return Dispatch(input, deps).run(); }

Json ingest_with_revisor(const std::string& node, const std::string& revisor, const std::string& exchange, const std::string& directory, const std::atomic<bool>* cancel) {
    constexpr int kRefusedResult = 2;  // the verdict says so itself
    lapilli::process::Spec spec;
    spec.argv = {node, node_path::join(revisor, "src/cli.mjs"), "cloud-build", "ingest", "--exchange", exchange, "--result", directory};
    spec.cwd = lapilli::fs::from_utf8(revisor);
    spec.max_stdout = 1u << 20;
    spec.stderr_tail_only = true;
    spec.max_stderr = 4096;
    const auto result = lapilli::process::run(spec, cancel);
    const bool ended = !result.spawn_error && !result.timed_out && !result.cancelled && !result.output_overflow && (result.exit_code == 0 || result.exit_code == kRefusedResult);
    auto verdict = ended ? lapilli::json::try_parse(result.out) : std::nullopt;
    if (!verdict) throw BuildError("revisor_ingest_failed");
    return std::move(*verdict);
}

} // namespace excubitor::revisor_build
