// Domain: federation
// Doing a request (src/federation/operations/service-operation.ts, self-operation.ts, stash-operation.ts,
// fetch-latest.ts and executeOperation of runner.ts). Services are started and stopped by the supervisor; a restart of
// Excubitor itself is asked of it too, and the next boot of the backend settles how that went. Each unit it is at is told to
// Job::progress (spec/interface/operations.md).
#pragma once

#include "bootstrap/bootstrap.hpp"
#include "local_control/service_adapter.hpp"
#include "operations/concordia_site.hpp"
#include "operations/mesh_source.hpp"
#include "operations/runner.hpp"
#include "operations/store.hpp"
#include "update/apply.hpp"
#include "update/steps.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::operations {

struct ExecuteDeps {
    std::function<std::shared_ptr<const Json>()> catalog;
    db::SharedDatabase* database = nullptr;
    OperationStore* store = nullptr;
    const update::UpdateSteps* steps = nullptr;
    const local_control::ServiceAdapter* control = nullptr;
    process::ExecCapture exec;
    /** The checkout this process runs in. */
    std::string root;
    std::optional<std::string> workspace_root;
    /** The commit this process started from. */
    std::optional<std::string> boot_hash;
    MeshSourceDeps mesh;
    ConcordiaSiteDeps concordia;
    bootstrap::Deps bootstrap;
    /** Runs a build Revisor asked for. */
    std::function<Outcome(const Job&, const Json& catalog)> build;
    /** Where a build waits for its place. */
    update::WorkSlots* slots = nullptr;
    /** For service.update. */
    update::ApplyDeps apply;
};

/** What a request keeps the others from: its service and its checkout, or for Excubitor's own everything. */
update::Occupancy occupancy_of(const Record& operation, const Json& catalog, const std::string& ars_root);

/** executeOperation */
Outcome execute(const Job& job, const ExecuteDeps& deps);

/** restartExcubitorViaLocalTool: the reason it was refused, or nullopt. */
std::optional<std::string> request_self_restart(const local_control::ServiceAdapter& control, const std::string& actor);

} // namespace excubitor::operations
