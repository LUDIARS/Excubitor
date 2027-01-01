// Domain: http-api
// What this site is asked to do, put together once: updates of the checkouts, the queue of operations of the screens and
// of the other sites, their chains, and a restart of Excubitor itself. full_backend makes one where services are controlled.
#pragma once

#include "backend/api_router.hpp"
#include "backend/catalog_state.hpp"
#include "backend/full_backend.hpp"
#include "chain/http_chains.hpp"
#include "chain/service_entrance.hpp"
#include "federation/mesh_node.hpp"
#include "federation/mesh_service.hpp"
#include "local_control/service_adapter.hpp"

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::backend {

struct SiteOperationsPartDeps {
    std::string root;
    /** Its own connections: a step is written while a build runs for minutes. */
    std::string db_path;
    const env::Reader* env = nullptr;
    const CatalogState* catalog = nullptr;
    const local_control::ServiceAdapter* control = nullptr;
    federation::MeshNode* mesh_node = nullptr;
    federation::MeshService* mesh = nullptr;
    chain::ServiceEntrance* entrance = nullptr;
    chain::HttpChains* screens = nullptr;
    /** The commit this process runs. */
    std::optional<std::string> boot_hash;
    NamedLog log;
};

/** Thread-safety: answer_peer() from any thread; the rest belongs to the owner. Everything in the deps outlives it. */
class SiteOperationsPart {
public:
    explicit SiteOperationsPart(SiteOperationsPartDeps deps);
    ~SiteOperationsPart();
    SiteOperationsPart(const SiteOperationsPart&) = delete;
    SiteOperationsPart& operator=(const SiteOperationsPart&) = delete;

    /** For the ServiceEntrance: the chains of operations, and which of them a restart leaves under way. */
    static std::vector<portus::ChainOperation> chain_operations();
    static bool goes_on(db::SharedDatabase& database, const portus::ChainRecord& chain);

    void add_routes(ApiRouter& router);
    /** A request of another site that is known already (MeshServiceOptions::operations). */
    std::optional<LocalResponse> answer_peer(const federation::Caller& caller, const HttpRequest& request);

    void start();
    /**
     * Starts nothing more. False when an operation is still running after `grace`: it may be a build of half an hour, so the
     * process should end without it, and the next one says that it was interrupted.
     */
    bool stop(std::chrono::milliseconds grace);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace excubitor::backend
