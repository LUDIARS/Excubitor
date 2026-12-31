// Domain: http-api
// @spec Server installation candidates
// New services to take in (src/discovery/): the git repositories next to this one that no catalog entry
// covers, and the catalog's folders that are not here. Read only.
//   GET /api/v1/discovery   the last scan; an old one is replaced in the background
#pragma once

#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "common/background_job.hpp"

#include <atomic>
#include <mutex>
#include <string>

namespace excubitor::backend {

/** discoverServices */
lapilli::Json discover_services(const lapilli::Json& catalog, const std::string& ars_root, const std::atomic<bool>* cancel = nullptr);

struct DiscoveryDeps {
    const CatalogState* catalog = nullptr;
    std::string ars_root;
    std::function<long long()> now_ms;
    /** EXCUBITOR_DISCOVERY_CACHE_MS */
    long long cache_ms = 30000;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

/** Thread-safety: thread-safe, except stop(), which is the owner's. Reentrancy: now_ms is called with the lock held and must not call back. */
class Discovery {
public:
    explicit Discovery(DiscoveryDeps deps);
    /** The first scan. */
    void start() { refresh(); }
    void stop() { job_.stop(); }
    [[nodiscard]] lapilli::Json current();

private:
    void refresh();

    DiscoveryDeps deps_;
    std::mutex mutex_;
    lapilli::Json result_;
    long long captured_at_ = 0;
    BackgroundJob job_;
};

void add_discovery_routes(ApiRouter& router, Discovery& discovery);

} // namespace excubitor::backend
