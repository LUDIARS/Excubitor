// Domain: resource-monitoring
// Synthetic or caller-supplied snapshots only. No process inspection or background work.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::memory {

using Millis = std::int64_t;
using Bytes = std::uint64_t;
struct Process {
    long long pid;
    long long parent;
    std::optional<Bytes> rss;
    std::optional<double> cpu_ms;
    std::optional<Millis> started;
};

struct Sample {
    std::optional<Bytes> rss;
    std::optional<double> cpu_percent;
    std::optional<std::size_t> count;
};

struct Point {
    Millis at;
    Bytes rss;
};

enum class Verdict { insufficient, ok, suspect, leaking };
struct Trend {
    Verdict verdict = Verdict::insufficient;
    std::optional<double> bytes_per_hour;
    std::optional<double> non_decreasing;
    std::size_t samples = 0;
};

Trend detect_leak(std::vector<Point> points, Millis window_ms, double threshold_per_hour, std::size_t min_samples,
                  std::optional<Millis> min_span = {});

// One instance per service, consumed by a single sampling loop. Missing data breaks continuity.
class Series {
public:
    explicit Series(std::size_t capacity);
    Sample observe(const std::vector<Process>& rows, long long root, Millis at, unsigned cpu_count);
    const std::vector<Point>& history() const { return history_; }
    void reset();

private:
    std::size_t capacity_;
    std::vector<Point> history_;
    std::optional<Millis> previous_time_;
    std::optional<Millis> started_;
    long long root_ = 0;
    unsigned cores_ = 0;
    struct Counter { std::optional<Millis> started; double cpu_ms; };
    std::map<long long, Counter> counters_;
};

// A single, already scoped series. Keep JS number semantics for fractional
// windows and min_samples. Missing CPU is excluded before choosing the window.
struct CpuPoint {
    double at_ms;
    std::optional<double> cpu;
};
struct CpuAlertOptions {
    double window_ms;
    double threshold_pct;
    double sustained_ratio;
    double min_samples;
    std::optional<double> min_span_ms = {};
};
enum class CpuVerdict { insufficient, ok, high };
struct CpuAlertResult {
    CpuVerdict verdict = CpuVerdict::insufficient;
    double high_ratio = 0;
    double avg_pct = 0;
    double max_pct = 0;
    std::size_t samples = 0;
    double span_ms = 0;
};
CpuAlertResult detect_sustained_cpu(std::vector<CpuPoint> points, const CpuAlertOptions& options);

struct MemoryPct {
    double at_ms;
    std::optional<double> pct;
};
struct MemoryAlertOptions {
    double window_ms;
    double warn_pct;
    double critical_pct;
    double sustained_ratio;
    double min_samples;
};
struct ResourceAlert {
    std::string key = "memory";
    std::string kind = "memory";
    std::string level;
    std::string message;
    double value_pct;
    double threshold_pct;
    Millis since;
};
using MemoryAlert = ResourceAlert;
// Pass only the preceding active "memory" timestamp for this same site.
std::optional<MemoryAlert> memory_alert(const std::vector<MemoryPct>& points, const MemoryAlertOptions& options,
                                        Millis now, std::optional<Millis> previous_since = {});

struct DiskUsage {
    std::string path;
    Bytes free_bytes;
    Bytes total_bytes;
};
// statfs fields only. The caller supplies authorized paths and an explicit provider.
struct DiskStats {
    double bavail;
    double blocks;
    double bsize;
};
using DiskSource = std::function<std::optional<DiskStats>(const std::string&)>;
struct DiskBatch {
    std::vector<DiskUsage> samples;
    std::size_t missing = 0;
    std::size_t invalid = 0;
};
DiskBatch sample_disks(const std::vector<std::string>& paths, const DiskSource& source);

struct ResourceRules {
    MemoryAlertOptions memory; // CPU shares sustained_ratio and min_samples.
    double cpu_window_ms;
    double cpu_threshold_pct;
    double disk_warn_pct;
    double disk_critical_pct;
};
struct ResourceSnapshot {
    Millis now;
    bool enabled;
    std::optional<double> memory_pct;
    std::vector<DiskUsage> disks;
    std::vector<CpuPoint> host_cpu;
};
struct ResourceSummary {
    std::vector<ResourceAlert> alerts;
    std::optional<Millis> evaluated_at;
};

// One site per instance, single writer. Reading never triggers sampling.
class ResourceAlerts {
public:
    void evaluate(const ResourceSnapshot& snapshot, const ResourceRules& rules);
    // Explicit opt-in. Supply CPU/memory and the evaluation timestamp before invoking the source.
    DiskBatch evaluate_with_disks(ResourceSnapshot snapshot, const ResourceRules& rules,
                                  const std::vector<std::string>& paths, const DiskSource& source);
    ResourceSummary current() const { return current_; }
private:
    std::vector<MemoryPct> history_;
    ResourceSummary current_;
};

struct CpuTicks { std::uint64_t idle, total; };
std::optional<double> host_cpu(CpuTicks before, CpuTicks after);
std::optional<Bytes> host_used(std::optional<Bytes> total, std::optional<Bytes> free);

} // namespace excubitor::memory
