// Domain: federation
// The mesh side of excubitor-backend: the loops (src/federation/payload-cache.ts every 10 s, peer-poller.ts
// every peer_poll_sec, src/overview/cache.ts every 10 s) and the monitoring routes for the other
// nodes (public-router.ts). A request for this node's health is answered from the
// last copy, never by collecting.
#pragma once

#include "backend/catalog_state.hpp"
#include "backend/http_relay.hpp"
#include "federation/health_payload.hpp"
#include "federation/inbound_auth.hpp"
#include "federation/mesh_node.hpp"
#include "monitor/local_observation.hpp"
#include "monitor/periodic.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::federation {

struct MeshServiceOptions {
    const env::Reader* env = nullptr;
    // Only enable when all authorization writers can synchronously invalidate the published state.
    bool monitoring_enabled = false;
    MeshNode* node = nullptr;
    db::SharedDatabase* database = nullptr;
    const backend::CatalogState* catalog = nullptr;
    SelfInfo self;
    std::function<std::string()> version;
    std::function<std::shared_ptr<const monitor::HealthRound>()> health;
    std::function<Json()> alerts;
    std::function<ListenerStatus()> listener;
    std::function<long long()> now_ms;
    std::function<void(const std::string& logger, int level, const std::string& message, const Json& fields)> log;
};

struct LocalPayloadView {
    Json payload;
    monitor::LocalObservationStatus observation;
    // Use the same clock reading for freshness and rendering.
    long long sampled_at = 0;
};

/** Thread-safety: thread-safe (the reads and routes), except start() and stop(), which are the owner's. Reentrancy: never stop() from MeshServiceOptions, it waits for that thread. */
class MeshService {
public:
    explicit MeshService(MeshServiceOptions options);
    ~MeshService() { stop(); }
    MeshService(const MeshService&) = delete;
    MeshService& operator=(const MeshService&) = delete;

    /** Collects the first copies, then starts the loops. */
    void start();
    void stop();

    /** The routes for peers. nullopt: not such a route. */
    std::optional<backend::LocalResponse> peer_route(const backend::HttpRequest& request);
    /** What a body on this path may hold. */
    static std::size_t body_limit(const std::string& path);
    static std::size_t max_body();

    /** localHealthPayload, collected now (for this node's own screens). */
    [[nodiscard]] Json payload() const;
    [[nodiscard]] LocalPayloadView local_payload_view() const;
    /** The last overview; null before the first. */
    [[nodiscard]] std::shared_ptr<const Json> overview() const;
    [[nodiscard]] std::vector<PeerState> peer_states() const;
    [[nodiscard]] MeshSettings settings() const;
    /** One question to a peer now (the screen's connection test). */
    PeerOutcome probe(const std::string& id);
    [[nodiscard]] std::vector<RemotePeer> monitoring_peers() const;
    [[nodiscard]] Json auth_status() const;
    [[nodiscard]] bool monitoring_enabled() const { return options_.monitoring_enabled; }

    void refresh_payload();
    void refresh_monitoring();
    void refresh_overview();
    /** One round over the peers allowed by the monitoring policy. */
    void poll_peers();

private:
    ProbeDeps probe_deps();
    std::shared_ptr<const monitor::HealthRound> capture_local_health(long long& now);
    monitor::LocalObservationStatus local_observation_status(long long now) const;
    Json with_peer_links(Json local) const;
    std::shared_ptr<const MonitoringSnapshot> monitoring_snapshot() const;
    std::mutex monitoring_refresh_mutex_;
    std::shared_ptr<const MonitoringSnapshot> monitoring_;
    std::shared_ptr<const Json> node_payload_;
    std::unique_ptr<monitor::PeriodicTask> monitoring_task_;

    MeshServiceOptions options_;
    mutable PeerStates states_;
    HealthPayloadDeps payload_deps_;
    InboundAuth auth_;
    mutable std::mutex mutex_;
    std::shared_ptr<const Json> payload_;
    std::shared_ptr<const Json> overview_;
    // Each published frame records the exact round used to build it.
    std::shared_ptr<const monitor::HealthRound> payload_round_;
    std::shared_ptr<const monitor::HealthRound> overview_round_;
    mutable monitor::LocalObservation local_observation_;
    std::unique_ptr<monitor::PeriodicTask> payload_task_;
    std::unique_ptr<monitor::PeriodicTask> overview_task_;
    std::unique_ptr<monitor::PeriodicTask> poll_task_;
};

} // namespace excubitor::federation
