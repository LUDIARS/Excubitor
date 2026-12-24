// Domain: launch
// What the supervisor starts on its own after a boot (SupervisorCatalogRuntime.initialize):
//   - runAutostart (process/autostart.ts): every service whose effective autostart is on
//     (service_prefs.autostart, else the catalog's), not disabled, of a local process runtime and
//     not already managed, is spawned with its injected environment. A failure is logged and the
//     next service is tried.
//   - startSelection (launch/orchestrator.ts) for the saved launch profile: the selection with its
//     dependencies and Corpus (when a selected service uses it), minus what the preflight finds
//     not ready, started tier by tier (infra, Cernere, Corpus, Corpus users, the rest) with
//     1.5 s between tiers.
// Without a `report`, the preflight decides readiness only (occupied ports do not change it, so the
// listener scan is left out).
#pragma once
#include "db/sqlite.hpp"
#include "process/service_spawn.hpp"
#include "supervisor/preflight.hpp"
#include "supervisor/control_result.hpp"
#include <lapilli/json.hpp>
#include <chrono>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::supervisor {

using lapilli::Json;

/** startTier: infra 0, cernere 1, corpus 2 (project_code, else code); Corpus users 3; the rest 5. */
int start_tier(const Json& service);

/** expandWithDependencies: each code after its depends_on (depth first, cycles cut). */
std::vector<std::string> expand_with_dependencies(const Json& services, const std::vector<std::string>& codes);

struct OrderedTier {
    int tier = 0;
    std::vector<Json> services;
};

/** orderForStart: the catalog services in `codes`, by tier, each tier in the order of `codes`. */
std::vector<OrderedTier> order_for_start(const Json& services, const std::vector<std::string>& codes);

/** effectiveAutostart: the DB override, else the catalog's autostart, else false. */
bool effective_autostart(const Json& service, const std::map<std::string, bool>& prefs);

/** withCorpusIfNeeded: "corpus" in front when a selected service uses Corpus (DB override, else uses_corpus). */
std::vector<std::string> with_corpus_if_needed(const Json& catalog, const std::vector<std::string>& selection,
                                               const std::map<std::string, bool>& corpus_prefs);

/** service_prefs.autostart / .uses_corpus that are set. */
std::map<std::string, bool> read_autostart_prefs(db::Database& database);
std::map<std::string, bool> read_corpus_prefs(db::Database& database);

struct LaunchProfile {
    bool configured = false;
    bool auto_launch = true;
    std::vector<std::string> selection;
    std::optional<long long> updated_at;
};

/** getLaunchProfile: row id 1, the defaults when it is missing. */
LaunchProfile read_launch_profile(db::Database& database);
/** saveLaunchProfile (configured from now on). */
void save_launch_profile(db::Database& database, const std::vector<std::string>& selection, bool auto_launch, long long now_ms);
/** setAutostartPref / setCorpusPref: nullopt goes back to the catalog's value and keeps the other column. */
void set_autostart_pref(db::Database& database, const std::string& code, std::optional<bool> value);
void set_corpus_pref(db::Database& database, const std::string& code, std::optional<bool> value);

struct LaunchItemResult {
    std::string code;
    bool ok = false;
    bool skipped = false;
    std::string message;
};

struct StartSelectionOptions {
    std::string actor = "launcher";
    /** controlService (the supervisor's direct executor). May throw. */
    std::function<ControlResult(const Json& service, const std::string& action, const std::string& actor)> control;
    PreflightDeps preflight;
    std::map<std::string, bool> corpus_prefs;
    std::function<bool()> should_stop = [] { return false; };
    /** The pause between tiers (returns early when stopping is fine). */
    std::function<void(std::chrono::milliseconds)> sleep;
    std::chrono::milliseconds tier_gap{1500};
};

/** `report`: gets the whole preflight, ports included (Node's launch/start answer shows it). */
std::vector<LaunchItemResult> start_selection(const Json& catalog, const std::vector<std::string>& codes,
                                              const StartSelectionOptions& options, std::vector<ServicePreflight>* report = nullptr);

/** stopSelection: the reverse of the start order. */
std::vector<LaunchItemResult> stop_selection(const Json& catalog, const std::vector<std::string>& codes, const std::string& actor,
                                             const std::function<ControlResult(const Json&, const std::string&, const std::string&)>& control);

struct AutostartResult {
    std::vector<std::string> started;
    std::vector<std::string> skipped;
    std::vector<std::string> failed;
};

struct AutostartDeps {
    std::map<std::string, bool> prefs;
    std::function<bool(const std::string& code)> is_managed;
    std::function<process::EnvList(const Json& service)> inject_env;
    /** spawnService(svc, { env }). Throws on failure. */
    std::function<void(const Json& service, const process::EnvList& env)> spawn;
    std::function<bool()> should_stop = [] { return false; };
    std::function<void(const std::string& code, const std::string& message)> on_failure =
        [](const std::string&, const std::string&) {};
};

AutostartResult run_autostart(const Json& catalog, const AutostartDeps& deps);

} // namespace excubitor::supervisor
