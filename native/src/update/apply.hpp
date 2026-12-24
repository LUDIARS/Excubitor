// Domain: update
// applyUpdate (src/update/apply.ts): fast-forward the checkout, install, build, and restart the service
// when it was running. It never runs beside the daily update. The outcome goes to audit_log
// ("service.update"), which is where /api/v1/deploy-status reads the last one.
#pragma once

#include "db/shared_database.hpp"
#include "local_control/service_adapter.hpp"
#include "update/steps.hpp"

#include <functional>
#include <string>

namespace excubitor::update {

struct ApplyDeps {
    db::SharedDatabase* database = nullptr;
    const UpdateSteps* steps = nullptr;
    const local_control::ServiceAdapter* control = nullptr;
    std::function<std::string()> new_id;
};

struct ApplyOptions {
    bool install = true;
    bool restart = true;
};

/** {"code", "ok", "steps"} */
Json apply_update(const Json& service, const std::string& actor, const ApplyOptions& options, const ApplyDeps& deps);

/** currentState: service_instances.state */
std::optional<std::string> current_state(db::Database& database, const std::string& code);

} // namespace excubitor::update
