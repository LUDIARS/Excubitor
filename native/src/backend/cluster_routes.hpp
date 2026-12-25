// Domain: http-api
// The databases this PC runs itself, for programs on this machine (src/local-postgres/router.ts, src/garnet-app/router.ts,
// src/test-clusters/router.ts):
//   GET  /api/v1/local-postgres, POST .../initialize, POST .../roles {rotate?}
//   GET  /api/v1/garnet-app, POST .../users {rotate?}
//   GET  /api/v1/test-clusters, POST .../credentials {rotate?}
// and pg-local's backups (src/pg-backup/router.ts):
//   GET  /api/v1/pg-backup, POST .../key {rotate?}, .../prune, .../drill {generation?, database?}, .../restore {database, generation?},
//        .../restore/:id/step {step}, .../restore/:id/publish, .../restore/:id/discard
// Names of Vault entries and whether they are set, never a value. One operation of a kind at a time.
#pragma once

#include "backend/api_router.hpp"
#include "garnet/setup.hpp"
#include "local_postgres/setup.hpp"
#include "pg_backup/admin.hpp"
#include "test_clusters/setup.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace excubitor::backend {

/** (logger, level, message, fields) */
using NamedLog = std::function<void(const std::string& logger, int level, const std::string& message, const lapilli::Json& fields)>;

/**
 * One operation at a time: 409 "busy" for the next, 500 with the reason when it fails.
 * Thread-safety: thread-safe. Reentrancy: run() from inside the operation is not allowed (it holds busy_).
 */
class OneAtATime {
public:
    OneAtATime(std::string name, NamedLog log) : name_(std::move(name)), log_(std::move(log)) {}
    /** `tell_result`: the log line holds what came of it. */
    LocalResponse run(const std::string& operation, const std::function<lapilli::Json()>& work, bool tell_result = true);

private:
    std::string name_;
    NamedLog log_;
    std::mutex busy_;
};

struct ClusterRoutesDeps {
    vault::SharedVault* vault = nullptr;
    /** The catalog's port of a service; nullopt without the entry. */
    std::function<std::optional<int>(const std::string& code)> port;
    std::function<long long()> now_ms;
    NamedLog log;
};
void add_cluster_routes(ApiRouter& router, const ClusterRoutesDeps& deps);
/** The turn its operations take, for one that no request asks for. */
std::shared_ptr<OneAtATime> add_pg_backup_routes(ApiRouter& router, pg_backup::Admin& admin, const NamedLog& log);

} // namespace excubitor::backend
