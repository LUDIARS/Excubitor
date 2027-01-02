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

InboundAuth::InboundAuth(InboundAuthDeps deps) : deps_(std::move(deps)), legacy_nonces_(kTokenSkewMs * 2) {}

std::variant<Caller, Refusal> InboundAuth::authenticate(const backend::HttpRequest& request, bool https, std::size_t max_body) {
    const auto snapshot = deps_.snapshot();
    if (!snapshot || !snapshot->configured) return Refusal{503, "mesh_security_unavailable"};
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
        return Refusal{403, "credential_exchange_disabled"};
    }
    if (!mode.empty() && mode != "legacy-monitor") return Refusal{401, "unsupported_auth_mode"};
    if (!https) return Refusal{403, "mesh_https_required"};
    return legacy(request, *snapshot, parts, signature, url->pathname);
}

std::variant<Caller, Refusal> InboundAuth::legacy(const backend::HttpRequest& request, const MonitoringSnapshot& snapshot, const SignedRequest& parts,
                                                  const std::string& signature, const std::string& path) {
    if (!is_legacy_monitor_request(parts.method, path)) return Refusal{403, "legacy_monitor_only"};
    // verifyMeshToken: with or without "Bearer ".
    std::string shown = request.header("authorization").value_or("");
    if (lapilli::text::ascii_lower(shown).starts_with("bearer ")) shown.erase(0, 7);
    shown = lapilli::text::js_trim(shown);
    if (shown.empty() || !lapilli::crypto::constant_time_equal(shown, snapshot.token)) return Refusal{401, "unauthorized"};
    const long long now = deps_.now_ms();
    if (std::llabs(now - parts.timestamp) > kTokenSkewMs) return Refusal{401, "stale_request"};
    const auto peer = std::find_if(snapshot.peers.begin(), snapshot.peers.end(), [&](const RemotePeer& entry) {
        return verify_with_token(entry.token, parts, signature);
    });
    if (deps_.snapshot().get() != &snapshot) return Refusal{503, "mesh_security_unavailable"};
    if (peer == snapshot.peers.end()) return Refusal{403, "peer_not_registered"};
    if (!legacy_nonces_.remember(peer->id + ":" + parts.nonce, now)) return Refusal{401, "replayed_request"};
    return Caller{peer->id, peer->name, "legacy-monitor", std::nullopt, std::nullopt, 0, {}};
}

} // namespace excubitor::federation
