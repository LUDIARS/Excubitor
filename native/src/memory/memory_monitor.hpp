// Domain: resource-monitoring
// The memory and CPU watch (src/memory/collector.ts, loop.ts, resource-alerts.ts): every
// memory_monitor.interval_sec it samples the running services, WSL and this machine into memory_samples,
// opens an error task for memory that keeps growing or a CPU that stays busy, and holds the alerts about
// this machine for the other sites (read by the federation health answer, never measured on request).
#pragma once

#include "memory/machine.hpp"
#include "memory/store.hpp"
#include "memory/wsl.hpp"
#include "monitor/docker_engine.hpp"
#include "monitor/periodic.hpp"
#include "monitor/process_snapshot.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::memory {

struct MemoryMonitorOptions {
    std::string db_path;
    /** The disks to watch when the catalog names none. */
    std::vector<std::string> default_disks;
    std::function<std::shared_ptr<const lapilli::Json>()> catalog;
    /** Null while there is no fresh process list. */
    std::function<monitor::ProcessSnapshotPtr()> processes;
    std::function<std::optional<std::map<std::string, monitor::DockerStat>>()> docker_stats;
    /** GET <memory.metrics_url>; nullopt when it gave no JSON object. */
    std::function<std::optional<lapilli::Json>(const std::string& url)> metrics;
    /** Unset: no WSL here. */
    std::function<std::optional<std::string>(const std::vector<std::string>& args)> wsl;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    /** The alerts after each round: {alerts, evaluated_at}. */
    std::function<void(const lapilli::Json& document)> push;
    std::function<void(const std::string& logger, int level, const std::string& message, const lapilli::Json& fields)> log;
};

/** Thread-safety: thread-safe (resource_alerts()), except start() and stop(), which are the owner's; the rest belongs to the round thread. Reentrancy: never stop() from MemoryMonitorOptions, it waits for that thread. */
class MemoryMonitor {
public:
    explicit MemoryMonitor(MemoryMonitorOptions options);
    ~MemoryMonitor();
    MemoryMonitor(const MemoryMonitor&) = delete;
    MemoryMonitor& operator=(const MemoryMonitor&) = delete;

    void start();
    void stop();
    /** One round, as the loop runs it. */
    void run_round();
    /** currentResourceAlerts(): {alerts, evaluated_at}. */
    [[nodiscard]] lapilli::Json resource_alerts() const;
    /** Hands the alerts to Node again (it just became ready). */
    void push();

private:
    void sample(const lapilli::Json& catalog, const std::map<std::string, RunningInstance>& running);
    std::vector<Sample> sample_service(const lapilli::Json& service, const RunningInstance& instance, const monitor::ProcessSnapshot* processes,
                                       const std::optional<std::map<std::string, monitor::DockerStat>>& docker, int cpus);
    void raise_leaks(const lapilli::Json& catalog, const std::map<std::string, RunningInstance>& running);
    void raise_busy(const lapilli::Json& catalog, const std::map<std::string, RunningInstance>& running);
    void evaluate_resources(const lapilli::Json& catalog);

    MemoryMonitorOptions options_;
    db::SharedDatabase database_;
    WslSampler wsl_;
    std::map<std::string, CpuMark> cpu_marks_;
    std::vector<Point> memory_pct_;
    mutable std::mutex mutex_;
    std::vector<ResourceAlert> alerts_;
    std::optional<long long> evaluated_at_;
    std::unique_ptr<monitor::PeriodicTask> task_;
};

/** fetchMemoryMetrics: the JSON object a service answers within 4 s. */
std::optional<lapilli::Json> fetch_metrics(const std::string& url);
/** normalizeMetrics: the numbers of process.memoryUsage(), at the top or under `memory`. */
std::optional<Sample> metrics_sample(const lapilli::Json& answer);

/** The leak watch of a service: its window and threshold (catalog `memory`). */
LeakOptions service_leak_options(const lapilli::Json& service);
/** The same for WSL (memory_monitor.wsl). */
LeakOptions wsl_leak_options(const lapilli::Json& catalog);
/** process or docker */
std::string primary_source(const lapilli::Json& service);
/** memory.enabled is not false. */
bool memory_watched(const lapilli::Json& service);

} // namespace excubitor::memory
