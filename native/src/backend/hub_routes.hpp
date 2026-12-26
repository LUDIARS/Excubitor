// Domain: http-api
// What Corpus, the hub over every project, reads of Excubitor (src/hub/router.ts):
//   GET /.well-known/corpus-service.json   what there is and how it is shown
//   GET /api/hub/health | summary | services | apps | errors
#pragma once

#include "backend/api_router.hpp"
#include "db/shared_database.hpp"

#include <functional>
#include <string>

namespace excubitor::backend {

/** `version` is the running one; "unknown" stands for an empty one. */
void add_hub_routes(ApiRouter& router, db::SharedDatabase& database, std::function<std::string()> version);

} // namespace excubitor::backend
