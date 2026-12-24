// Domain: scanner
// The watching half of Excubitor (src/scanner/loop.ts, health-loop.ts, inventory-loop.ts, health-cache.ts,
// src/process-snapshot/loop.ts) in excubitor-backend.exe:
//   processes   every 60 s: the process list
//   health      every monitor.health_interval_sec: probes, DB, cache, Discord
//   inventory   every monitor.inventory_interval_sec: containers, git, versions on disk
// What the Node backend still reads (the health cache, the process list) is handed to it after each round.
#pragma once

#include "common/env.hpp"
#include "db/shared_database.hpp"
#include "monitor/docker_engine.hpp"
#include "monitor/downtime.hpp"
#include "monitor/health_state.hpp"
#include "monitor/inventory.hpp"
#include "monitor/periodic.hpp"
#include "monitor/port_report.hpp"
#include "monitor/process_snapshot.hpp"

#include <lapilli/json.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::monitor {

/** HealthCacheSnapshot: the last whole round. */
struct HealthRound {
    long long started_at = 0;
    long long completed_at = 0;
    long long interval_ms = 0;
    HealthResults results;

    /** What Node's publishHealthResults() takes. */
    [[nodiscard]] lapilli::Json push_json() const;
};

struct MonitorOptions {
    std::string db_path;
    std::string root;
    std::string hostname;
    const env::Reader* env = nullptr;
    std::function<std::shared_ptr<const lapilli::Json>()> catalog;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    std::function<std::string(const lapilli::Json& catalog)> excubitor_disk_version;
    std::function<std::optional<daily::DiscordConfig>()> discord;
    /** Hands a document to the Node backend ("health" or "process-snapshot"); a failure is only a missed copy. */
    std::function<void(const std::string& name, const lapilli::Json& document)> push;
    std::function<void(const std::string& logger, int level, const std::string& message, const lapilli::Json& fields)> log;
    /** EXCUBITOR_PORT_REPORT_CACHE_MS */
    long long port_report_ms = 5000;
    /** How long to wait before a suspicious round is checked again. */
    std::chrono::milliseconds recheck_delay{5000};
};

/** Thread-safety: thread-safe (the reads and use_catalog()), except start() and stop(), which are the owner's. Reentrancy: never stop() from MonitorOptions, it waits for those threads. */
class Monitor {
public:
    explicit Monitor(MonitorOptions options);
    ~Monitor();
    Monitor(const Monitor&) = delete;
    Monitor& operator=(const Monitor&) = delete;

    void start();
    void stop();
    /** Hands the last round and process list to Node again (it just became ready). */
    void push_all();
    /** `docker.host` of a freshly read catalog. */
    void use_catalog(const lapilli::Json& catalog);

    /** Reads the container states again soon (a service was just started or stopped). */
    void sync_docker_soon();

    /** One health round, as the loop runs it. */
    void run_health_round();

    [[nodiscard]] std::shared_ptr<const HealthRound> health() const;
    [[nodiscard]] EngineEndpoint docker_endpoint() const;
    ProcessSnapshotStore& processes() { return processes_; }
    PortReportCache& ports() { return ports_; }
    DowntimeReader& downtime() { return downtime_; }
    /** The connection the routes read with (the loops write with their own). */
    db::SharedDatabase& read_database() { return read_database_; }

private:
    void sample_processes();
    InventoryDeps inventory_deps();
    std::optional<std::set<std::string>> images();

    MonitorOptions options_;
    db::SharedDatabase database_;
    db::SharedDatabase read_database_;
    ProcessSnapshotStore processes_;
    PortReportCache ports_;
    DowntimeReader downtime_;
    mutable std::mutex mutex_;
    std::shared_ptr<const HealthRound> round_;
    EngineEndpoint docker_;
    std::string docker_seen_;
    std::atomic<bool> stopping_{false};
    std::unique_ptr<PeriodicTask> process_task_;
    std::unique_ptr<PeriodicTask> health_task_;
    std::unique_ptr<PeriodicTask> inventory_task_;
    /** Runs only when woken. */
    std::unique_ptr<PeriodicTask> docker_task_;
};

/** monitor.<key> of the catalog, else the default. */
double monitor_setting(const lapilli::Json& catalog, const char* key, double fallback);

} // namespace excubitor::monitor
