// Domain: local-control
// SupervisorCatalogRuntime (src/local-control/catalog-runtime.ts):
//   refresh():    loadCatalog -> syncCatalog (the services table) -> publish (topology, the
//                 catalog services the process side reads, global env) -> the code map. Refreshes
//                 run one at a time; a failed one leaves the last good catalog in place.
//   initialize(): refresh, reconcile the processes, then (unless safe mode, a daily update or a
//                 stop request) autostart and the saved launch profile's auto-launch.
#pragma once
#include "db/sqlite.hpp"
#include <lapilli/json.hpp>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::supervisor {

using lapilli::Json;

struct CatalogSyncResult {
    int upserted = 0;
    int deactivated = 0;
};

/**
 * syncCatalog: drops rows left with a NULL id, upserts every service (catalog_snapshot is
 * JSON.stringify of it, a new row gets `new_id()`) and soft-deletes the services no longer listed.
 */
CatalogSyncResult sync_catalog(db::Database& database, const Json& catalog, const std::function<std::string()>& new_id);

struct CatalogRuntimeDeps {
    /** loadCatalog(runtimeConfigPath). Throws when the catalog is invalid. */
    std::function<Json()> load;
    /** syncCatalog. */
    std::function<void(const Json& catalog)> sync;
    /** setTopologyFromCatalog / setCatalogServices / setGlobalEnv. */
    std::function<void(const Json& catalog)> publish;
};

/** Thread-safety: thread-safe (one refresh() at a time). Reentrancy: CatalogRuntimeDeps runs inside refresh(): it may call service(), but not refresh(). */
class CatalogRuntime {
public:
    explicit CatalogRuntime(CatalogRuntimeDeps deps);

    /** Throws what load / sync / publish threw. */
    Json refresh();
    [[nodiscard]] std::optional<Json> service(const std::string& code) const;

private:
    CatalogRuntimeDeps deps_;
    std::mutex refresh_mutex_;
    mutable std::mutex services_mutex_;
    std::map<std::string, Json> services_;
};

struct CatalogStartup {
    std::function<void(const Json& catalog)> reconcile;
    /** detectSafeMode(). */
    std::function<bool()> safe_mode = [] { return false; };
    std::function<void(const Json& catalog, const std::function<bool()>& should_stop)> autostart;
    /** The launch profile's auto-launch, when configured with a selection (startSelection). */
    std::function<void(const Json& catalog, const std::function<bool()>& should_stop)> auto_launch;
};

/** initialize({ shouldStop, skipAutostart }). Throws what the refresh or the reconcile threw. */
Json initialize_catalog(CatalogRuntime& runtime, const CatalogStartup& startup, const std::function<bool()>& should_stop,
                        bool skip_autostart);

} // namespace excubitor::supervisor
