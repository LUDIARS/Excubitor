// Domain: http-api
// Claude Code on an error task (src/index.ts):
//   GET  /api/v1/auto-fix/runs[?error_task_id=]     the last 50 runs
//   POST /api/v1/error-tasks/:id/auto-fix           repair, publish the branch, restart, check (auto_fix/repair_runner)
//   POST /api/v1/error-tasks/:id/investigate        read only
// A repair in a checkout with uncommitted changes is 409 checkout_dirty.
// Both POSTs answer when the run has ended, which may take minutes.
#pragma once

#include "auto_fix/repair_runner.hpp"
#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "db/shared_database.hpp"

namespace excubitor::backend {

struct AutoFixRoutesDeps {
    db::SharedDatabase* database = nullptr;
    const CatalogState* catalog = nullptr;
    auto_fix::RepairRunner* runner = nullptr;
};

void add_auto_fix_routes(ApiRouter& router, const AutoFixRoutesDeps& deps);

} // namespace excubitor::backend
