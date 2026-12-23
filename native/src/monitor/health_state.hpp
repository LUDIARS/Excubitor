// What a health round writes and tells (src/scanner/health-state.ts, host-process.ts scanHostProcesses,
// downtime-alert.ts): service_instances and liveness_history in one transaction, then the Discord
// messages for services down longer than the threshold and for their recovery.
//
// Two additions over Node (spec/plan/duet-ops-requirements.md):
//   - when many services drop in the same round the watcher itself is the suspect: the round is
//     checked again before it counts (MassDrop), and what is still down is told in one message
//   - `watch: { always_on: false }` in the catalog keeps a service out of the messages
#pragma once

#include "daily/daily_scheduler.hpp"
#include "db/shared_database.hpp"
#include "monitor/health_probe.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::monitor {

using HealthResults = std::map<std::string, ServiceHealth>;

struct HealthChange {
    std::string code;
    bool up = false;
};

/** scanHostProcesses: running / stopped for every service with process_match. */
void write_host_scan(db::SharedDatabase& database, const lapilli::Json& services, const std::set<std::string>& images);

/** syncHealthyServiceStates' writes; returns the services whose state changed. not_configured is skipped. */
std::vector<HealthChange> write_health_states(db::SharedDatabase& database, const lapilli::Json& services, const HealthResults& results,
                                              long long now_ms, long long heartbeat_ms);

/** The pids recorded for these services while running or pending. */
std::map<std::string, long long> recorded_pids(db::SharedDatabase& database, const std::vector<std::string>& codes);

/** The services whose last recorded check was good. */
std::set<std::string> last_seen_up(db::SharedDatabase& database);

/** The services that were up and now fail, when they are so many that the watcher is the suspect; else empty. */
std::vector<std::string> mass_drop(const std::set<std::string>& up_before, const HealthResults& results);

struct AlertDeps {
    std::function<std::optional<daily::DiscordConfig>()> config;
    /** Throws when Discord did not take the message. */
    std::function<void(const std::string& webhook_url, const std::string& content)> send;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

/** processDowntimeAlerts */
void process_downtime_alerts(db::SharedDatabase& database, const lapilli::Json& services, const HealthResults& results,
                             long long now_ms, const AlertDeps& deps);

/** "1h 2m", "3m 4s", "5s" */
std::string format_duration(long long ms);
/** new Date(ms).toISOString() */
std::string iso_time(long long ms);

} // namespace excubitor::monitor
