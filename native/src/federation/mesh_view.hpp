// Domain: federation
// The mesh as the screen shows it (src/federation/mesh-view.ts, the older view of mesh-routes.ts): the nodes, who
// reaches whom, and which node looks after which service. Made of this node's health answer and the peers' last ones.
#pragma once

#include "federation/peer_states.hpp"
#include "monitor/local_observation.hpp"

#include <vector>

namespace excubitor::federation {

/** buildMeshView */
Json mesh_view(const Json& self, const std::vector<PeerState>& peers, long long now_ms, long long stale_after_ms,
               const monitor::LocalObservationStatus& observation);
/** Local coverage from the same cached observation as mesh_view. */
Json local_coverage_view(const Json& self, bool stale);
/** legacyNodeView; `base_url` is empty for a peer that is gone. */
Json legacy_node_view(const PeerState& peer, const std::string& base_url, long long now_ms, long long stale_after_ms);

} // namespace excubitor::federation
