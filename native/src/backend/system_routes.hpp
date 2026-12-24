// Domain: http-api
// GET /api/v1/system (src/index.ts: the modes and versions the WebUI shows) and GET /api/v1/topology
// (the URL / port environment every service gets), answered by excubitor-backend.exe.
#pragma once

#include "backend/api_router.hpp"
#include "backend/boot_mode.hpp"
#include "backend/catalog_state.hpp"

#include <lapilli/json.hpp>

#include <mutex>
#include <optional>
#include <string>

namespace excubitor::backend {

/**
 * The versions, resolved in the background (git) and read by the requests.
 * Thread-safety: thread-safe (every operation holds mutex_). Reentrancy: calls nothing back.
 */
class VersionState {
public:
    /** Once at startup: what EXCUBITOR_SERVICE_VERSION would hold. */
    void set_runtime(const std::string& version);
    /** The build version of the checkout on disk now (null when the catalog names none). */
    void set_build(lapilli::Json build);
    [[nodiscard]] lapilli::Json runtime() const;
    [[nodiscard]] lapilli::Json build() const;

private:
    mutable std::mutex mutex_;
    std::optional<std::string> runtime_;
    lapilli::Json build_;
};

/** `versions` and `catalog` must outlive the router. */
void add_system_routes(ApiRouter& router, const BootMode& mode, const VersionState& versions, const CatalogState& catalog,
                       const env::Reader& env);

} // namespace excubitor::backend
