// Domain: federation
// What this node tells the others about itself (src/federation/coverage.ts, coverage-prefs.ts, node-snapshot.ts,
// node-info.ts, node-health.ts, settings.ts and the read side of operations/store.ts). Everything is there
// already: the last health round, the database, what was noted at the start. Nothing here probes a service or
// asks a peer.
#pragma once

#include "common/env.hpp"
#include "db/shared_database.hpp"
#include "federation/peer_states.hpp"
#include "monitor/monitor.hpp"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::federation {

/** federationSettings: the catalog's `federation:` with its defaults. */
struct MeshSettings {
    long long peer_poll_ms = 60'000;
    long long peer_timeout_ms = 5'000;
    long long stale_after_ms = 180'000;
    /** EXCUBITOR_FEDERATION_ALERT_NOTIFY: this node tells of silent peers and of alerts. */
    bool alert_notify = false;
    long long peer_down_after_ms = 300'000;
};
MeshSettings mesh_settings(const Json& catalog, const env::Reader& env);

struct ListenerStatus {
    bool enabled = false;
    /** "host:port" of every address in use. */
    std::vector<std::string> listening;
    std::optional<std::string> error;
    /** Whether they answer in HTTPS. */
    bool tls = false;

    [[nodiscard]] Json json() const;
};

/** resolveCoverage: [{code, name, project_code, kind, covered, source}], without the disabled services. */
Json resolve_coverage(const Json& services, const std::map<std::string, bool>& prefs);
std::map<std::string, bool> read_coverage_prefs(db::Database& database);
/** nullopt: back to the catalog's default. */
void set_coverage_pref(db::Database& database, const std::string& code, std::optional<bool> covered);

/** isServerInstallCandidate */
bool is_server_install_candidate(const Json& service);

/** summarizeServices over the active services: {service, services_total, up, down, unknown, open_errors}. */
Json services_summary(db::Database& database);
/** localNodeSnapshot: {node, summary, services, host}. */
Json node_snapshot(db::Database& database, const std::string& node);
/** listRecentOperations(limit).map(toSummary). Throws when a row holds an unknown action, state or source. */
Json recent_operations(db::Database& database, int limit);
/** resolveUpdateSource: null for a value that is neither. */
Json update_source(const env::Reader& env);

/** localPlatform; `node_version` is that of the Node.js still beside this program. */
Json platform_info(const std::string& hostname, const std::string& node_version);

struct SelfInfo {
    std::string node;
    Json platform;
    std::optional<std::string> git_branch;
    std::optional<std::string> git_hash;
    long long started_at = 0;
};

struct HealthPayloadDeps {
    const env::Reader* env = nullptr;
    db::SharedDatabase* database = nullptr;
    PeerStore* peers = nullptr;
    const PeerStates* states = nullptr;
    SelfInfo self;
    /** selfReportedVersion() */
    std::function<std::string()> version;
    std::function<std::shared_ptr<const monitor::HealthRound>()> health;
    /** currentResourceAlerts().alerts */
    std::function<Json()> alerts;
    std::function<ListenerStatus()> listener;
};
/** localHealthPayload */
Json health_payload(const HealthPayloadDeps& deps, const Json& catalog, long long now_ms);

} // namespace excubitor::federation
