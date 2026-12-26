// Domain: http-api
// Updates (src/update/router.ts, src/update/daily/router.ts):
//   GET  /api/v1/updates[?fetch=1]           every checkout's distance from origin (cached, refreshed in the background)
//   GET  /api/v1/services/:code/update       one, after a fetch       POST: fast-forward, install, build, restart; with `ctx` as a chain
//   GET  /api/v1/services/:code/commits | branches
//   GET / PUT /api/v1/daily-update           POST /api/v1/daily-update/runs/:id/recover
//   GET  /api/v1/deploy-status               new in C++ (duet-ops-requirements.md #9): how far the last change got
#pragma once

#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "chain/http_chains.hpp"
#include "common/background_job.hpp"
#include "db/shared_database.hpp"
#include "operations/operation_chains.hpp"
#include "update/apply.hpp"

#include <atomic>
#include <mutex>
#include <vector>

namespace excubitor::backend {

struct UpdatesDeps {
    const CatalogState* catalog = nullptr;
    const update::Checkouts* checkouts = nullptr;
    std::function<long long()> now_ms;
    /** EXCUBITOR_UPDATE_CACHE_MS */
    long long cache_ms = 300000;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

/**
 * The list of every service's update state.
 * Thread-safety: thread-safe, except stop(), which is the owner's. Reentrancy: now_ms is called with the lock held and must not call back.
 */
class Updates {
public:
    explicit Updates(UpdatesDeps deps) : deps_(std::move(deps)) {}
    void start() { refresh(false); }
    void stop() { job_.stop(); }

    struct Snapshot {
        std::vector<update::UpdateStatus> updates;
        bool fetched = false;
        /** 0: nothing read yet (every note is "refreshing"). */
        long long captured_at = 0;
        bool refreshing = false;
    };
    /** `fetch`: also ask origin when the copy at hand did not. */
    [[nodiscard]] Snapshot snapshot(bool fetch);
    /** The copy at hand; starts nothing. */
    [[nodiscard]] Snapshot last() const;

private:
    void refresh(bool fetch);
    void check(bool fetch, const std::atomic<bool>& cancel);

    UpdatesDeps deps_;
    mutable std::mutex mutex_;
    Snapshot copy_;
    /** Asked for while a check without it was under way: that one goes on with a fetch. */
    std::atomic<bool> fetch_wanted_{false};
    std::atomic<bool> fetching_{false};
    BackgroundJob job_;
};

struct UpdateRoutesDeps {
    const CatalogState* catalog = nullptr;
    const update::Checkouts* checkouts = nullptr;
    db::SharedDatabase* database = nullptr;
    update::ApplyDeps apply;
    /** Unset: service.update is no chain here. */
    chain::HttpChains* chains = nullptr;
    operations::OperationChains* operation_chains = nullptr;
    /** For the chain. */
    operations::AcceptDeps accept;
};

void add_update_routes(ApiRouter& router, Updates& updates, UpdateRoutesDeps deps);

/** What deploy_stage() looks at. */
struct DeployFacts {
    std::optional<long long> behind;
    std::optional<bool> last_update_ok;
    /** match, mismatch or unknown: the version on disk against the one the running service reports. */
    std::string versions = "unknown";
    std::string state = "unknown";
    std::optional<bool> health_ok;
};
struct DeployStage {
    /** update_failed, behind, restart_pending, unhealthy, stopped, done or unknown */
    std::string stage;
    /** One sentence in Japanese. */
    std::string reason;
};
DeployStage deploy_stage(const DeployFacts& facts);

} // namespace excubitor::backend
