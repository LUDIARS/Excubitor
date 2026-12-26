// Domain: http-api
// The log routes (src/log/sse.ts, query-router.ts and src/index.ts):
//   GET   /api/v1/services/:code/logs, /api/v1/logs[?codes=a,b]   Server-Sent Events: open, log, ping
//   GET   /api/v1/services/:code/logs/recent, /api/v1/logs/recent the lines kept in memory
//   GET   /api/v1/logs/llm                                         the `llm` channel of the JSONL files
//   GET   /api/v1/logs/query                                       the past logs, JSONL and Parquet
//   GET   /api/v1/error-tasks[?state=], PATCH /api/v1/error-tasks/:id
//   GET   /api/v1/error-rules, POST /api/v1/error-rules
// Other than Node: a PATCH / POST body with a wrong field is 400 (Node wrote it, or answered 500), and the
// first /logs/llm already holds the lines (Node answered an empty list and read them afterwards).
#pragma once

#include "backend/api_router.hpp"
#include "db/shared_database.hpp"
#include "log/log_service.hpp"

namespace excubitor::backend {

struct LogRoutesDeps {
    log::LogService* logs = nullptr;
    db::SharedDatabase* database = nullptr;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    /** EXCUBITOR_RECENT_LOG_CACHE_MS */
    long long llm_cache_ms = 5000;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

void add_log_routes(ApiRouter& router, LogRoutesDeps deps);

/** ops.last_log of a service: {at, level, line}, null when no line was seen. */
lapilli::Json last_log_view(const log::LogBus& bus, const std::string& code);

/** QueryParamsSchema of /api/v1/logs/query: the issues zod 3 names (empty when the parameters are fine). */
lapilli::Json log_query_issues(const ApiRequest& request);

} // namespace excubitor::backend
