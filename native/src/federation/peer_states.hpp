// Domain: federation
// What the last question to each peer brought (src/federation/peer-cache.ts, peer-response.ts, peer-probe.ts,
// monitoring-block.ts), in memory. The screens and this node's own health answer read it; only the poller and
// the connection test ask a peer.
#pragma once

#include "federation/mesh_client.hpp"
#include "federation/peer_store.hpp"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::federation {

/** FEDERATION_HEALTH_SCHEMA: raised with every change older nodes cannot read. */
inline constexpr int kHealthSchema = 2;
/** BootstrapRepositorySchema */
inline constexpr const char* kRepositoryPattern = "^(?:LUDIARS/[A-Za-z0-9][A-Za-z0-9_-]*|VGA-GLAB/(?:GLAB-Hub|Amicii))$";

/** The peer's health answer, checked against the contract. Null: none so far. */
using PeerPayload = std::shared_ptr<const Json>;

struct PeerState {
    std::string peer_id;
    /** As registered here. */
    std::string name;
    /** up, down, unauthorized, unregistered or pending */
    std::string status = "pending";
    std::optional<long long> latency_ms;
    std::optional<long long> checked_at;
    std::optional<long long> last_ok_at;
    std::optional<std::string> error;
    /** Stays when a later question fails. */
    PeerPayload payload;
    std::optional<long long> payload_received_at;

    /** The name the peer gives itself, else the registered one. */
    [[nodiscard]] std::string node() const;
    [[nodiscard]] bool stale(long long now_ms, long long stale_after_ms) const;
    /** toPeerLink */
    [[nodiscard]] Json link() const;
};

struct PeerOutcome {
    bool ok = false;
    std::string status;
    std::optional<long long> latency_ms;
    std::optional<std::string> error;
    PeerPayload payload;
    std::optional<int> http_status;
};

/** classifyPeerResponse: an answer that breaks the contract counts as down and is shown nowhere. */
PeerOutcome classify_peer_response(const PeerCallResult& result, long long latency_ms);
/** isLocalMonitoringBlock: this node's own configuration kept it from asking. */
bool is_local_monitoring_block(const std::optional<std::string>& error);

/**
 * Safe for several threads.
 * Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: calls nothing back.
 */
class PeerStates {
public:
    void record(const RemotePeer& peer, const PeerOutcome& outcome, long long now_ms);
    void forget(const std::string& id);
    /** Drops the peers that are no longer enabled. */
    void prune(const std::set<std::string>& enabled);
    /** The enabled peers in the store's order; pending when not asked yet. */
    [[nodiscard]] std::vector<PeerState> of(const std::vector<PeerIdentity>& peers) const;

private:
    mutable std::mutex mutex_;
    std::map<std::string, PeerState> states_;
};

struct ProbeDeps {
    std::function<PeerCallResult(const RemotePeer& peer, long long timeout_ms)> fetch;
    std::function<long long()> now_ms;
    std::function<bool(const RemotePeer&, const PeerOutcome&, bool)> publish_result;
};
/** probePeer: asks once, then records the outcome here and in the database. */
PeerOutcome probe_peer(const ProbeDeps& deps, const RemotePeer& peer, long long timeout_ms);

} // namespace excubitor::federation
