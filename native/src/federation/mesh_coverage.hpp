// Domain: federation
#pragma once
#include <lapilli/json.hpp>
#include <optional>
#include <span>

namespace excubitor::federation {
// Borrowed snapshots after schema validation and scope checks. No wire parsing.
struct CoveragePeer {
    const lapilli::Json* payload;
    std::optional<double> received_at;
};
// Unsupported sort keys yield no view. Malformed internal documents may throw.
std::optional<lapilli::Json> mesh_coverage(const lapilli::Json& self,
    std::span<const CoveragePeer> peers, double now, double stale_after_ms);

// Self first, then one row per peer in input order, including missing payloads.
// These four fields are independent of code collation and service grouping.
lapilli::Json mesh_node_counts(const lapilli::Json& self,
    std::span<const CoveragePeer> peers, double now, double stale_after_ms);

// Directed observations from already validated, display-safe snapshots.
// No partial list when the reporter or destination cannot be sorted.
std::optional<lapilli::Json> mesh_links(const lapilli::Json& self,
    std::span<const CoveragePeer> peers, double now, double stale_after_ms);
}
