// Domain: http-api
// The reading routes about services (src/index.ts, src/scanner/ports-router.ts,
// src/process-snapshot/router.ts):
//   GET /api/v1/services, /api/v1/services/:code     serviceRowView, plus `ops` (below)
//   GET /api/v1/services/:code/liveness              the history of the last minutes
//   GET /api/v1/services/:code/function-metrics      the service's own /v1/instrumentation/functions
//   GET /api/v1/ports, /api/v1/processes/snapshot
//
// `ops` is new in C++ (duet-ops-requirements.md #3, #4, #7, #8): whether the service is meant to run, its
// importance, since when it is down, how it last ended, how it restarts, why its state is unknown, and its
// newest log line.
#pragma once

#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "monitor/monitor.hpp"

namespace excubitor::backend {

struct ServiceRoutesOptions {
    std::string hostname;
    std::function<long long()> now_ms;
    /** EXCUBITOR_FUNCTION_METRICS_TIMEOUT_MS */
    long long function_metrics_timeout_ms = 10000;
    /** The newest log line of a service ({at, level, line}), null when none was seen. */
    std::function<lapilli::Json(const std::string& code)> last_log;
};

void add_service_routes(ApiRouter& router, monitor::Monitor& monitor, const CatalogState& catalog, ServiceRoutesOptions options);

/** servicePortView's four fields, in order. */
lapilli::Json service_port_view(const lapilli::Json& catalog_snapshot, bool snapshot_readable, const std::optional<long long>& observed_port);

/** reconcileStatus: match, mismatch or unknown. */
std::string reconcile_status(const std::optional<std::string>& disk, const std::optional<std::string>& reported);

} // namespace excubitor::backend
