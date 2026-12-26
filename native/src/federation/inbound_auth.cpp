// Domain: federation
#include "federation/inbound_auth.hpp"

#include "common/json_fields.hpp"
#include "common/number_text.hpp"
#include "federation/mesh_policy.hpp"
#include "federation/mesh_proof.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <cmath>

namespace excubitor::federation {
namespace {

/** PROOF_WINDOW_MS and SIGNATURE_MAX_SKEW_MS */
constexpr long long kProofWindowMs = 30'000;
constexpr long long kTokenSkewMs = 5 * 60'000;

bool is_nonce(const std::string& text) {
    const auto allowed = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; };
    return text.size() >= 16 && text.size() <= 128 && std::all_of(text.begin(), text.end(), allowed);
}

/** Number(header) when it is a safe integer; the senders write plain digits. */
std::optional<long long> timestamp_of(const std::string& text) {
    constexpr std::size_t kMaxDigits = 15;
    if (text.empty() || text.size() > kMaxDigits || !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; })) return std::nullopt;
    return require_integer<long long>(text);
}

} // namespace

bool NonceCache::remember(const std::string& nonce, long long now_ms) {
    std::lock_guard lock(mutex_);
    if (now_ms - pruned_at_ > retention_ms_ / 4) {
        std::erase_if(seen_, [now_ms](const auto& entry) { return entry.second <= now_ms; });
        pruned_at_ = now_ms;
    }
    const auto found = seen_.find(nonce);
    if (found != seen_.end() && found->second > now_ms) return false;
    seen_[nonce] = now_ms + retention_ms_;
    return true;
}

std::size_t NonceCache::size() const {
    std::lock_guard lock(mutex_);
    return seen_.size();
}

bool remember_mesh_nonce(db::SharedDatabase& database, const std::string& subject, const std::string& nonce, long long expires_at, long long now_ms) {
    // Bounds what a flood can store; a full table lets nobody in.
    constexpr std::int64_t kMaxNonces = 100'000;
    bool fresh = false;
    database.transaction([&](db::Database& db) {
        db.run("DELETE FROM mesh_request_nonces WHERE expires_at <= ?1", {std::int64_t{now_ms}});
        const auto rows = db.all("SELECT COUNT(*) FROM mesh_request_nonces");
        if (rows.empty() || db::as_integer(rows[0][0]).value_or(kMaxNonces) >= kMaxNonces) return;
        fresh = db.run("INSERT OR IGNORE INTO mesh_request_nonces(subject, nonce, expires_at) VALUES (?1, ?2, ?3)", {subject, nonce, std::int64_t{expires_at}}) == 1;
    });
    return fresh;
}

InboundAuth::InboundAuth(InboundAuthDeps deps) : deps_(std::move(deps)), legacy_nonces_(kTokenSkewMs * 2) {}

std::variant<Caller, Refusal> InboundAuth::authenticate(const backend::LocalRequest& request, bool https, std::size_t max_body) {
    MeshPolicy policy;
    try {
        policy = read_mesh_policy(*deps_.env);
    } catch (const std::exception&) {
        return Refusal{503, "mesh_security_unavailable"};
    }
    const std::string signature = request.header(kSignatureHeader).value_or("");
    SignedRequest parts;
    parts.method = request.method;
    parts.nonce = request.header(kNonceHeader).value_or("");
    const auto timestamp = timestamp_of(request.header(kTimestampHeader).value_or(""));
    const auto url = lapilli::url::parse("http://node" + request.target);
    if (signature.empty() || !is_nonce(parts.nonce) || !timestamp || !url) return Refusal{401, "signature_required"};
    parts.timestamp = *timestamp;
    parts.path = url->pathname + url->search;
    if (request.method != "GET" && request.method != "HEAD") parts.body = request.body;
    if (parts.body.size() > max_body) return Refusal{413, "body_too_large"};

    const std::string mode = request.header(kModeHeader).value_or("");
    if (mode == "cr-v1") {
        // The migration switch keeps monitoring alive; it never stands in for Cernere.
        if (!policy.config) return Refusal{503, "mesh_security_unavailable"};
        return workload(request, *policy.config, parts, signature, https);
    }
    if (!mode.empty() && mode != "legacy-monitor") return Refusal{401, "unsupported_auth_mode"};
    return legacy(request, policy, parts, signature, url->pathname);
}

std::variant<Caller, Refusal> InboundAuth::workload(const backend::LocalRequest& request, const MeshConfig& config, const SignedRequest& parts,
                                                    const std::string& signature, bool https, const std::string* expected) {
    constexpr std::size_t kMaxAuthorization = 32'775;
    if (!https) return Refusal{403, "mesh_https_required"};
    const std::string subject = request.header(kSubjectHeader).value_or("");
    const std::string audience = request.header(kAudienceHeader).value_or("");
    const auto peers = deps_.peers->cached();
    const auto peer = std::find_if(peers.begin(), peers.end(), [&](const RemotePeer& entry) {
        const PeerPolicy* policy = config.peer(entry.id);
        return entry.enabled && policy != nullptr && policy->mode == "cr-v1" && policy->subject == subject;
    });
    if (peer == peers.end() || audience != config.subject || (expected != nullptr && peer->id != *expected)) return Refusal{403, "peer_not_registered"};
    if (std::llabs(deps_.now_ms() - parts.timestamp) > kProofWindowMs) return Refusal{401, "stale_request"};
    const std::string authorization = request.header("authorization").value_or("");
    if (!authorization.starts_with("Bearer ") || authorization.size() > kMaxAuthorization) return Refusal{401, "unauthorized"};
    const std::string token = authorization.substr(7);
    auto told = claims_of(config, token, subject);
    if (const auto* refused = std::get_if<Refusal>(&told)) return *refused;
    WorkloadClaims& claims = std::get<WorkloadClaims>(told);
    if (!verify_proof(claims.public_key, parts, audience, token, signature)) return Refusal{401, "invalid_workload_proof"};
    const long long accepted = deps_.now_ms();
    if (claims.expires_at <= accepted || std::llabs(accepted - parts.timestamp) > kProofWindowMs) return Refusal{401, "stale_request"};
    try {
        if (!remember_mesh_nonce(*deps_.database, subject, parts.nonce, claims.expires_at, accepted)) return Refusal{401, "replayed_request"};
    } catch (const std::exception&) {
        return Refusal{503, "replay_store_unavailable"};
    }
    Caller caller{peer->id, peer->name, "cr-v1", subject, audience, claims.expires_at, std::move(claims.grants)};
    caller.reauthorize = [this, caller, token] { return refreshed(caller, token); };
    return caller;
}

std::variant<WorkloadClaims, Refusal> InboundAuth::claims_of(const MeshConfig& config, const std::string& token, const std::string& subject) const {
    try {
        return validate_claims(deps_.client->introspect(config, token), config.subject, subject, deps_.now_ms());
    } catch (const AuthorityUnavailable&) {
        // Refused all the same, but not as revoked: the caller would drop what it keeps for an outage.
        return Refusal{503, "authority_unavailable"};
    } catch (const std::exception&) {
        // Revoked or false: no other way in.
        return Refusal{401, "workload_authentication_failed"};
    }
}

std::optional<RemotePeer> InboundAuth::registered(const std::string& id) const {
    const auto known = deps_.peers->cached();
    const auto found = std::find_if(known.begin(), known.end(), [&](const RemotePeer& entry) { return entry.id == id && entry.enabled; });
    return found == known.end() ? std::nullopt : std::optional(*found);
}

std::variant<Caller, Refusal> InboundAuth::linked(const std::string& service, const std::string& grant, const KeyCheck& is_key_of) {
    MeshPolicy policy;
    try {
        policy = read_mesh_policy(*deps_.env);
    } catch (const std::exception&) {
        return Refusal{503, "mesh_security_unavailable"};
    }
    if (!policy.config) return Refusal{503, "mesh_security_unavailable"};
    const auto id = policy.config->linked_peer(service);
    const auto peer = id ? registered(*id) : std::nullopt;
    if (!peer) return Refusal{403, "peer_not_registered"};
    const std::string& subject = policy.config->peer(*id)->subject;
    auto told = claims_of(*policy.config, grant, subject);
    if (const auto* refused = std::get_if<Refusal>(&told)) return *refused;
    WorkloadClaims claims = std::get<WorkloadClaims>(std::move(told));
    if (!is_key_of(service, public_key_fingerprint(claims.public_key))) return Refusal{401, "invalid_workload_proof"};
    Caller caller{peer->id, peer->name, "cr-v1", subject, policy.config->subject, claims.expires_at, std::move(claims.grants)};
    caller.reauthorize = [this, caller, grant] { return refreshed(caller, grant); };
    return caller;
}

Caller InboundAuth::refreshed(Caller caller, const std::string& token) const {
    const MeshPolicy policy = read_mesh_policy(*deps_.env);
    const PeerPolicy* peer = policy.config ? policy.config->peer(caller.peer_id) : nullptr;
    const std::string subject = caller.subject.value_or("");
    const std::string audience = caller.audience.value_or("");
    if (peer == nullptr || peer->mode != "cr-v1" || peer->subject != subject || policy.config->subject != audience || !registered(caller.peer_id)) {
        throw MeshError("peer_revoked");
    }
    const Json current = deps_.client->introspect(*policy.config, token);
    auto claims = validate_claims(current, audience, subject, deps_.now_ms());
    caller.expires_at = claims.expires_at;
    caller.grants = std::move(claims.grants);
    return caller;
}

std::variant<Caller, Refusal> InboundAuth::authenticate_execution(const backend::LocalRequest& headers, SignedRequest target, const MeshConfig& config,
                                                                  const RemotePeer& peer) {
    const auto timestamp = timestamp_of(headers.header(kTimestampHeader).value_or(""));
    if (!timestamp) return Refusal{401, "stale_request"};
    target.timestamp = *timestamp;
    target.nonce = headers.header(kNonceHeader).value_or("");
    return workload(headers, config, target, headers.header(kSignatureHeader).value_or(""), peer.base_url.starts_with("https:"), &peer.id);
}

std::variant<Caller, Refusal> InboundAuth::legacy(const backend::LocalRequest& request, const MeshPolicy& policy, const SignedRequest& parts,
                                                  const std::string& signature, const std::string& path) {
    if (!is_legacy_monitor_request(parts.method, path)) return Refusal{403, "legacy_monitor_only"};
    // verifyMeshToken: with or without "Bearer ".
    std::string shown = request.header("authorization").value_or("");
    if (lapilli::text::ascii_lower(shown).starts_with("bearer ")) shown.erase(0, 7);
    shown = lapilli::text::js_trim(shown);
    if (shown.empty() || !lapilli::crypto::constant_time_equal(shown, deps_.mesh_token())) return Refusal{401, "unauthorized"};
    const long long now = deps_.now_ms();
    if (std::llabs(now - parts.timestamp) > kTokenSkewMs) return Refusal{401, "stale_request"};
    const auto peers = deps_.peers->cached();
    const auto peer = std::find_if(peers.begin(), peers.end(), [&](const RemotePeer& entry) {
        return entry.enabled && policy.legacy_monitor(entry.id) && !entry.token.empty() && verify_with_token(entry.token, parts, signature);
    });
    if (peer == peers.end()) return Refusal{403, "peer_not_registered"};
    if (!legacy_nonces_.remember(peer->id + ":" + parts.nonce, now)) return Refusal{401, "replayed_request"};
    return Caller{peer->id, peer->name, "legacy-monitor", std::nullopt, std::nullopt, 0, {}};
}

} // namespace excubitor::federation
