// Domain: http-api
// The reviews of every checkout, <workspace>/<repo>/review/<YYYY-MM-DD>/REVIEW*.md and review/latest.json (src/reviews/router.ts):
//   GET /api/v1/reviews
//   GET /api/v1/reviews/:repo
//   GET /api/v1/reviews/:repo/:date/:file
#pragma once

#include "backend/api_router.hpp"

#include <string>

namespace excubitor::backend {

void add_review_routes(ApiRouter& router, const std::string& ars_root);

} // namespace excubitor::backend
