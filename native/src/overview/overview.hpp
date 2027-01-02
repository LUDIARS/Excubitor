// Domain: scanner
// The first screen's traffic lights (src/overview/model.ts, snapshot.ts): every site with its services by project,
// from the last health round and the peers' last answers. A service nobody looked at is never shown as well.
#pragma once

#include "db/sqlite.hpp"
#include "federation/health_payload.hpp"
#include "monitor/monitor.hpp"

#include <lapilli/json.hpp>

#include <memory>
#include <string>
#include <vector>

namespace excubitor::overview {

using lapilli::Json;

/** groupOverviewServices: rows with `project` and a component's fields. */
Json group_services(const Json& rows);

struct OverviewInput {
    std::string node;
    /** readProjectView() */
    Json projects;
    bool profile_configured = false;
    std::set<std::string> startup;
    std::shared_ptr<const monitor::HealthRound> health;
    std::vector<federation::PeerState> peers;
    long long peer_stale_after_ms = 0;
    long long now_ms = 0;
};
/** collectOverview */
void append_peer_sites(Json& sites, const std::vector<federation::PeerState>& peers, long long now_ms, long long stale_after_ms);
Json collect_overview(const OverviewInput& input);
/** Mark the local rows unobserved on a response copy. */
void mark_local_unobserved(Json& overview);

} // namespace excubitor::overview
