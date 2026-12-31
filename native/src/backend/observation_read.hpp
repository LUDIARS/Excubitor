// Domain: http-api
// Read projections for isolated integration. No routes or access decisions here.
// Callers must enforce the existing access boundary and supply trusted target keys.
#pragma once
#include "backend/series_read.hpp"
#include "log/observation.hpp"
#include "scanner/health_pass.hpp"

namespace excubitor::backend {

lapilli::Json cached_health(const scanner::Snapshot& snapshot, const std::string& code);
lapilli::Json recent_summaries(const log::Ring& ring, const log::Filter& filter, std::size_t limit);
} // namespace excubitor::backend
