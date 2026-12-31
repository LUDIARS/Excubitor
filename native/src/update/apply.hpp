// Domain: update
// applyUpdate (src/update/apply.ts): fast-forward the checkout, build, and restart the service
// when it was running. It never runs beside the daily update, nor beside another operation on the same service or checkout. The outcome goes to audit_log
// ("service.update"), which is where /api/v1/deploy-status reads the last one.
#pragma once

#include "db/shared_database.hpp"
#include "local_control/service_adapter.hpp"
#include "update/progress.hpp"
#include "update/steps.hpp"
#include "update/work_slots.hpp"

#include <functional>
#include <string>

namespace excubitor::update {

struct ApplyDeps {
    db::SharedDatabase* database = nullptr;
    const UpdateSteps* steps = nullptr;
    const local_control::ServiceAdapter* control = nullptr;
    std::function<std::string()> new_id;
    WorkSlots* slots = nullptr;
};

struct ApplyOptions {
    bool install = false;
    bool restart = true;
};

/** {"code", "ok", "steps"}; a `busy` step when something is in its way. */
Json apply_update(const Json& service, const std::string& actor, const ApplyOptions& options, const ApplyDeps& deps);
/** The same for a caller that has seen to that. */
Json run_update(const Json& service, const std::string& actor, const ApplyOptions& options, const ApplyDeps& deps, Progress& progress);

/** False for what is never brought up to date from its checkout here: signed artifacts and Excubitor's own parts. */
bool is_checkout_target(const std::string& code);

/** What it keeps the other operations from. */
Occupancy occupancy_of(const Json& service);

/** currentState: service_instances.state */
std::optional<std::string> current_state(db::Database& database, const std::string& code);

} // namespace excubitor::update
