// Domain: federation
// The mesh side of excubitor-backend.exe: the loops (src/federation/payload-cache.ts every 10 s, peer-poller.ts
// with alert-dispatch.ts every peer_poll_sec, src/overview/cache.ts every 10 s) and the routes for the other
// nodes (public-router.ts, src/vault/vault-federation.ts). A request for this node's health is answered from the
// last copy, never by collecting.
#pragma once

#include "backend/catalog_state.hpp"
#include "backend/http_relay.hpp"
#include "daily/daily_scheduler.hpp"
#include "federation/alerts.hpp"
#include "federation/health_payload.hpp"
#include "federation/inbound_auth.hpp"
#include "federation/mesh_node.hpp"
#include "monitor/periodic.hpp"
#include "vault/vault.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::federation {

struct MeshServiceOptions {
    const env::Reader* env = nullptr;
    MeshNode* node = nullptr;
    db::SharedDatabase* database = nullptr;
    const backend::CatalogState* catalog = nullptr;
    vault::SharedVault* vault = nullptr;
    SelfInfo self;
    std::function<std::string()> version;
    std::function<std::shared_ptr<const monitor::HealthRound>()> health;
    std::function<Json()> alerts;
    std::function<ListenerStatus()> listener;
    std::function<std::optional<daily::DiscordConfig>()> discord;
    /** Throws when Discord did not take it. */
    std::function<void(const std::string& webhook_url, const std::string& content)> send;
    /** What a known peer may ask to be done (backend/operation_routes); nullopt: not such a route. */
    std::function<std::optional<backend::LocalResponse>(const Caller& caller, const backend::LocalRequest& request)> operations;
    /** The head office's Colab jobs on this site (backend/colab_routes). */
    std::function<std::optional<backend::LocalResponse>(const Caller& caller, const backend::LocalRequest& request)> colab;
    std::function<long long()> now_ms;
    std::function<void(const std::string& logger, int level, const std::string& message, const Json& fields)> log;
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
    std::optional<backend::LocalResponse> peer_route(const backend::LocalRequest& request);
    /** What a body on this path may hold. */
    static std::size_t body_limit(const std::string& path);
    static std::size_t max_body();
    /** For what is asked again later (operations/reauthorize). */
    InboundAuth& auth() { return auth_; }

    /** localHealthPayload, collected now (for this node's own screens). */
    [[nodiscard]] Json payload() const;
    /** The last overview; null before the first. */
    [[nodiscard]] std::shared_ptr<const Json> overview() const;
    [[nodiscard]] std::vector<PeerState> peer_states() const;
    [[nodiscard]] MeshSettings settings() const;
    /** One question to a peer now (the screen's connection test). */
    PeerOutcome probe(const RemotePeer& peer);

    void refresh_payload();
    void refresh_overview();
    /** One round over every enabled peer, then the alerts. */
    void poll_peers();

private:
    ProbeDeps probe_deps();
    void tell_alerts(const MeshSettings& settings);
    backend::LocalResponse deliver_vault(const Caller& caller, const backend::LocalRequest& request) const;

    MeshServiceOptions options_;
    PeerStates states_;
    HealthPayloadDeps payload_deps_;
    InboundAuth auth_;
    AlertNotifier notifier_;
    mutable std::mutex mutex_;
    std::shared_ptr<const std::string> payload_;
    std::shared_ptr<const Json> overview_;
    std::unique_ptr<monitor::PeriodicTask> payload_task_;
    std::unique_ptr<monitor::PeriodicTask> overview_task_;
    std::unique_ptr<monitor::PeriodicTask> poll_task_;
};

} // namespace excubitor::federation
