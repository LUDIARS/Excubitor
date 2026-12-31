// Domain: http-api
#pragma once
#include "backend/http_relay.hpp"
#include "db/sqlite.hpp"
#include <lapilli/json.hpp>

namespace excubitor::backend {
// Call only after local browser admission. No ownership of any sampling loop.
std::optional<LocalResponse> series_read(const LocalRequest& request, const std::string& db_path);
lapilli::Json process_series(db::Database& database, const std::string& code, std::int64_t now_ms, int window_min,
                             const std::optional<std::string>& instance = {});
} // namespace excubitor::backend
