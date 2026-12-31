// Domain: launch
// The catalog by project (src/launch/grouping.ts, readProjectView of src/launch/router.ts): what the
// launcher's plan and the project cards show.
#pragma once

#include "db/sqlite.hpp"
#include "monitor/downtime.hpp"

#include <lapilli/json.hpp>

#include <map>
#include <optional>
#include <set>
#include <string>

namespace excubitor::backend {

/** serviceTier: the catalog's, else local-app for runtime app, else saas. */
std::string service_tier(const lapilli::Json& service);
/** parseTierFilter: the known names in "saas,infra"; nullopt (every tier) when there are none. */
std::optional<std::set<std::string>> parse_tier_filter(const std::string& raw);
/** TIER_ORDER */
const std::vector<std::string>& tier_order();

/** stateByCode: running / stopped from the last health check, else the instance's state. */
std::map<std::string, std::string> read_states(db::Database& database);

struct PlanInput {
    std::map<std::string, std::string> states;
    std::set<std::string> selection;
    std::optional<std::set<std::string>> tiers;
    /** service_prefs.uses_corpus */
    std::map<std::string, bool> corpus_prefs;
    /** service_prefs.autostart */
    std::map<std::string, bool> autostart_prefs = {};
};
/** buildPlanProjects */
lapilli::Json plan_projects(const lapilli::Json& services, const PlanInput& input);

/** readProjectView: the plan's projects with git, version, health and the downtime of a day. */
lapilli::Json project_view(const lapilli::Json& plan, db::Database& database, const std::map<std::string, monitor::DowntimeSummary>& downtime);

} // namespace excubitor::backend
