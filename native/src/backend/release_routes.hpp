// Domain: http-api
// The distributions of releases/*.yaml (src/release/router.ts):
//   GET  /api/v1/releases             the manifests
//   GET  /api/v1/releases/:name       one with where its repositories are and what commit they are at
//   POST /api/v1/releases/:name/build {version?, skipBuild?, skipInstall?, skipArchive?}; one build at a time, else 409 build_in_progress
#pragma once

#include "backend/api_router.hpp"

#include <functional>
#include <string>

namespace excubitor::backend {

struct ReleaseRoutesDeps {
    /** The checkout: `releases/` is in it and relative paths start there. */
    std::string root;
    std::function<lapilli::Json()> catalog;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};
void add_release_routes(ApiRouter& router, const ReleaseRoutesDeps& deps);

} // namespace excubitor::backend
