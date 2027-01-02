// Domain: http-api
// The memory routes (src/memory/router.ts):
//   GET /api/v1/memory/summary   the newest sample of every service, WSL target and this machine
//   GET /api/v1/memory/series    one target's samples of the last minutes
#pragma once

#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "db/shared_database.hpp"

namespace excubitor::backend {

void add_memory_routes(ApiRouter& router, const CatalogState& catalog, db::SharedDatabase& database, std::function<long long()> now_ms);

} // namespace excubitor::backend
