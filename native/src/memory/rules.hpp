// Domain: resource-monitoring
// What a series of samples says (src/memory/leak.ts, cpu-alert.ts, cpu-rate.ts, resource-alert-rules.ts):
// memory that keeps growing, a CPU that stays busy, and the alerts about this machine's disks, memory and
// CPU. No I/O.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace excubitor::memory {

/** One value at a time (epoch ms). */
struct Point {
    double t = 0;
    double value = 0;
};

struct LeakOptions {
    double window_ms = 0;
    double threshold_bytes_per_hour = 0;
};

struct LeakResult {
    /** insufficient, ok, suspect or leaking */
    std::string verdict = "insufficient";
    double slope_bytes_per_hour = 0;
    double monotonic_ratio = 0;
    std::optional<double> baseline_bytes;
    std::optional<double> latest_bytes;
    int samples = 0;
    double span_ms = 0;

    [[nodiscard]] lapilli::Json to_json() const;
};

/** detectLeak: at least 8 samples over half the window; growth by the least-squares slope, not by single steps. */
LeakResult detect_leak(std::vector<Point> rss, const LeakOptions& options);

struct BusyOptions {
    double window_ms = 0;
    double threshold_pct = 0;
    double sustained_ratio = 0;
    double min_samples = 0;
};

struct BusyResult {
    /** insufficient, ok or high */
    std::string verdict = "insufficient";
    double high_ratio = 0;
    double average_pct = 0;
    double maximum_pct = 0;
    int samples = 0;
    double span_ms = 0;
};

/** detectSustainedCpu */
BusyResult detect_sustained(std::vector<Point> pct, const BusyOptions& options);

/** The CPU time of a process tree at one moment. */
struct CpuMark {
    double cpu_ms = 0;
    double at_ms = 0;
    long long pid = 0;
};
/** cpuPctFromDelta: percent of the whole machine; nullopt when no time went by or the counter went back. */
std::optional<double> cpu_pct_from(const CpuMark& before, const CpuMark& now, int cpu_count);

struct DiskUsage {
    std::string path;
    double free_bytes = 0;
    double total_bytes = 0;
};

struct ResourceRules {
    double disk_free_warn_pct = 10;
    double disk_free_critical_pct = 5;
    double memory_warn_pct = 90;
    double memory_critical_pct = 97;
    double memory_window_ms = 600000;
    double cpu_threshold_pct = 85;
    double cpu_window_ms = 900000;
    double sustained_ratio = 0.8;
    double min_samples = 8;
};

struct ResourceAlert {
    /** disk:<path>, memory or cpu */
    std::string key;
    std::string kind;
    /** warn or critical */
    std::string level;
    std::string message;
    double value_pct = 0;
    double threshold_pct = 0;
    /** When it was first seen (epoch ms). */
    long long since = 0;

    [[nodiscard]] lapilli::Json to_json() const;
};

/** evaluateResourceAlerts; `since` is left at 0. */
std::vector<ResourceAlert> evaluate_resource_alerts(const std::vector<DiskUsage>& disks, const std::vector<Point>& memory_pct,
                                                    const std::vector<Point>& cpu_pct, const ResourceRules& rules);

} // namespace excubitor::memory
