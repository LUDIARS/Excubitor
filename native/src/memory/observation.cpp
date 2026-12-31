// Domain: resource-monitoring
#include "memory/observation.hpp"
#include <lapilli/text.hpp>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <set>
#include <stdexcept>

namespace excubitor::memory {
namespace {
double percent(double fraction) {
    return std::round(std::clamp(fraction, 0.0, 1.0) * 1000.0) / 10.0;
}
std::string display(double n) {
    if (n == 0) return std::string("0");
    char text[64];
    const auto [end, error] = std::to_chars(text, text + sizeof(text), n, std::chars_format::fixed);
    if (error != std::errc{} || !std::isfinite(n)) throw std::out_of_range("resource alert value");
    return std::string(text, end);
}
double rounded_tenth(double value) {
    const double scaled = value * 10;
    const double base = std::floor(scaled);
    return (base + (scaled - base >= 0.5 ? 1 : 0)) / 10;
}
} // namespace

// src/memory/store.ts toCpuSamples and cpu-alert.ts detectSustainedCpu.
// No wall clock, task creation, collection or process lookup here.
CpuAlertResult detect_sustained_cpu(std::vector<CpuPoint> points, const CpuAlertOptions& options) {
    const double span = options.min_span_ms.value_or(options.window_ms / 2);
    if (!std::isfinite(options.window_ms) || options.window_ms <= 0 ||
        !std::isfinite(options.threshold_pct) || options.threshold_pct <= 0 ||
        !std::isfinite(options.sustained_ratio) || options.sustained_ratio < 0 || options.sustained_ratio > 1 ||
        !std::isfinite(options.min_samples) || options.min_samples <= 0 || !std::isfinite(span) || span < 0)
        throw std::invalid_argument("invalid CPU alert options");

    CpuAlertResult result;
    std::erase_if(points, [](const CpuPoint& p) {
        return !std::isfinite(p.at_ms) || !p.cpu || !std::isfinite(*p.cpu);
    });
    if (points.empty()) return result;
    std::stable_sort(points.begin(), points.end(), [](const CpuPoint& a, const CpuPoint& b) {
        return a.at_ms < b.at_ms;
    });
    const double newest = points.back().at_ms;
    const auto first = std::lower_bound(points.begin(), points.end(), newest - options.window_ms,
        [](const CpuPoint& p, double start) { return p.at_ms < start; });
    result.samples = static_cast<std::size_t>(points.end() - first);
    const double count = static_cast<double>(result.samples);
    if (count < options.min_samples) return result;
    result.span_ms = newest - first->at_ms;
    if (result.span_ms < span) return result;

    double sum = 0, peak = 0;
    std::size_t high = 0;
    for (auto it = first; it != points.end(); ++it) {
        const double cpu = *it->cpu;
        if (cpu >= options.threshold_pct) ++high;
        sum += cpu;
        peak = std::max(peak, cpu);
    }
    // Math.round ties go toward positive infinity, including negative values.
    result.high_ratio = static_cast<double>(high) / count;
    result.avg_pct = rounded_tenth(sum / count);
    result.max_pct = rounded_tenth(peak);
    result.verdict = result.high_ratio >= options.sustained_ratio ? CpuVerdict::high : CpuVerdict::ok;
    return result;
}

// resource-alert-rules.ts memoryAlert + resource-alerts.ts withSince.
// No clock reads, active-state storage, or notification side effects.
std::optional<MemoryAlert> memory_alert(const std::vector<MemoryPct>& points, const MemoryAlertOptions& options,
                                        Millis now, std::optional<Millis> previous_since) {
    if (!(options.critical_pct > 0 && options.critical_pct <= 100) || options.warn_pct > 100)
        throw std::invalid_argument("invalid memory alert threshold");
    std::vector<CpuPoint> samples;
    samples.reserve(points.size());
    for (const auto& p : points) samples.push_back({p.at_ms, p.pct});
    const auto result = detect_sustained_cpu(std::move(samples),
        {options.window_ms, options.warn_pct, options.sustained_ratio, options.min_samples});
    if (result.verdict != CpuVerdict::high) return std::nullopt;

    // The warning gate counts unrounded samples. Severity uses the rounded average.
    const bool critical = result.avg_pct >= options.critical_pct;
    MemoryAlert alert;
    alert.level = critical ? "critical" : "warn";
    alert.message = "メモリ使用率 平均 " + display(result.avg_pct) + "% / 最大 " + display(result.max_pct) +
                    "% (" + display(std::round(options.window_ms / 60000)) + " 分間)";
    alert.value_pct = result.avg_pct;
    alert.threshold_pct = critical ? options.critical_pct : options.warn_pct;
    alert.since = previous_since.value_or(now);
    return alert;
}

// src/memory/resource-sampler.ts: trim only to test emptiness, deduplicate
// exact names and preserve their first occurrence. Never infer default paths.
DiskBatch sample_disks(const std::vector<std::string>& paths, const DiskSource& source) {
    if (!source) throw std::invalid_argument("missing disk provider");
    DiskBatch batch;
    std::set<std::string> seen;
    const auto count = [](double n) { return std::isfinite(n) && n >= 0 && std::trunc(n) == n; };
    for (const auto& path : paths) {
        if (lapilli::text::js_trim(path).empty() || !seen.insert(path).second) continue;
        std::optional<DiskStats> stats;
        try {
            stats = source(path);
        } catch (const std::exception&) {
            ++batch.missing;
            continue;
        }
        if (!stats) {
            ++batch.missing;
            continue;
        }
        const auto [available, blocks, size] = *stats;
        if (!count(available) || !count(blocks) || !count(size) || available > blocks) {
            ++batch.invalid;
            continue;
        }
        // Match Node's Number multiplication before converting to unsigned bytes.
        const double total = blocks * size;
        if (!(total < 0x1p64)) {
            ++batch.invalid;
            continue;
        }
        batch.samples.push_back({path, static_cast<Bytes>(available * size), static_cast<Bytes>(total)});
    }
    return batch;
}

DiskBatch ResourceAlerts::evaluate_with_disks(ResourceSnapshot snapshot, const ResourceRules& rules,
                                              const std::vector<std::string>& paths, const DiskSource& source) {
    if (!snapshot.disks.empty()) throw std::invalid_argument("multiple disk inputs");
    DiskBatch batch;
    if (snapshot.enabled) {
        batch = sample_disks(paths, source);
        snapshot.disks = batch.samples;
    }
    evaluate(snapshot, rules);
    return batch;
}

// resource-alerts.ts: the caller supplies only already sampled data for one site.
void ResourceAlerts::evaluate(const ResourceSnapshot& snapshot, const ResourceRules& rules) {
    ResourceSummary next{{}, snapshot.now};
    if (!snapshot.enabled) {
        history_.clear();
        current_ = std::move(next);
        return;
    }
    if (!(rules.disk_warn_pct > 0 && rules.disk_warn_pct <= 100 &&
          rules.disk_critical_pct > 0 && rules.disk_critical_pct <= 100))
        throw std::invalid_argument("invalid disk threshold");

    std::map<std::string, Millis> previous;
    for (const auto& item : current_.alerts) previous[item.key] = item.since;
    const auto since = [&](const std::string& key) {
        const auto found = previous.find(key);
        return found == previous.end() ? snapshot.now : found->second;
    };
    constexpr double gib = 1073741824.0;
    for (const auto& disk : snapshot.disks) {
        if (!disk.total_bytes) continue;
        const auto free = static_cast<double>(disk.free_bytes);
        const auto total = static_cast<double>(disk.total_bytes);
        const auto pct = rounded_tenth(free / total * 100);
        if (pct >= rules.disk_warn_pct) continue;
        const bool critical = pct < rules.disk_critical_pct;
        const auto key = "disk:" + disk.path;
        next.alerts.push_back({key, "disk", critical ? "critical" : "warn",
            "ストレージ残り " + display(pct) + "% (" + display(rounded_tenth(free / gib)) +
            " GiB / " + display(rounded_tenth(total / gib)) + " GiB) " + disk.path,
            pct, critical ? rules.disk_critical_pct : rules.disk_warn_pct, since(key)});
    }

    const double now = static_cast<double>(snapshot.now);
    const double keep = now - std::max(rules.memory.window_ms, rules.cpu_window_ms);
    auto history = history_;
    if (snapshot.memory_pct) history.push_back({now, snapshot.memory_pct});
    std::erase_if(history, [keep](const MemoryPct& point) { return point.at_ms < keep; });
    if (auto alert = memory_alert(history, rules.memory, snapshot.now, since("memory")))
        next.alerts.push_back(std::move(*alert));

    std::vector<CpuPoint> cpu;
    for (const auto& point : snapshot.host_cpu)
        if (point.at_ms >= now - rules.cpu_window_ms) cpu.push_back(point);
    const auto result = detect_sustained_cpu(std::move(cpu), {rules.cpu_window_ms, rules.cpu_threshold_pct,
        rules.memory.sustained_ratio, rules.memory.min_samples});
    if (result.verdict == CpuVerdict::high) {
        next.alerts.push_back({"cpu", "cpu", "warn",
            "CPU 使用率 平均 " + display(result.avg_pct) + "% / 最大 " + display(result.max_pct) +
            "% (" + display(std::round(rules.cpu_window_ms / 60000)) + " 分間の " +
            display(std::round(result.high_ratio * 100)) + "% が " + display(rules.cpu_threshold_pct) + "% 以上)",
            result.avg_pct, rules.cpu_threshold_pct, since("cpu")});
    }
    // Publish only a complete evaluation. A rejected snapshot cannot advance since or the window.
    history_ = std::move(history);
    current_ = std::move(next);
}

std::optional<double> host_cpu(CpuTicks before, CpuTicks after) {
    if (before.idle > before.total || after.idle > after.total || after.total <= before.total || after.idle < before.idle)
        return std::nullopt;
    const auto idle = after.idle - before.idle;
    const auto total = after.total - before.total;
    if (idle > total) return std::nullopt;
    return percent(1.0 - static_cast<double>(idle) / static_cast<double>(total));
}

std::optional<Bytes> host_used(std::optional<Bytes> total, std::optional<Bytes> free) {
    if (!total || !free || !*total || *free > *total) return std::nullopt;
    return *total - *free;
}

Series::Series(std::size_t capacity) : capacity_(capacity) {
    if (!capacity) throw std::invalid_argument("empty sample capacity");
}

void Series::reset() {
    counters_.clear();
    previous_time_.reset();
    history_.clear();
    started_.reset();
    root_ = 0;
    cores_ = 0;
}

Sample Series::observe(const std::vector<Process>& rows, long long root, Millis at, unsigned cpu_count) {
    if (at < 0 || root <= 0) { reset(); return {}; }
    std::map<long long, const Process*> by_pid;
    std::map<long long, std::vector<long long>> children;
    for (const auto& row : rows) {
        if (row.pid <= 0) continue;
        if (!by_pid.emplace(row.pid, &row).second) { reset(); return {}; }
        children[row.parent].push_back(row.pid);
    }
    if (!by_pid.contains(root)) { reset(); return {}; }
    const auto started = by_pid.at(root)->started;
    if (root_ != root || started_ != started || (previous_time_ && at <= *previous_time_)) reset();

    std::set<long long> seen;
    std::vector<long long> pending{root};
    std::optional<Bytes> rss{0};
    std::map<long long, Counter> current;
    double delta = 0;
    bool comparable = previous_time_ && cpu_count && cores_ == cpu_count;
    while (!pending.empty()) {
        const auto pid = pending.back();
        pending.pop_back();
        if (!seen.insert(pid).second) continue;
        const auto& row = *by_pid.at(pid);
        if (rss && row.rss && *row.rss <= std::numeric_limits<Bytes>::max() - *rss) *rss += *row.rss;
        else rss.reset();
        if (row.cpu_ms && std::isfinite(*row.cpu_ms) && *row.cpu_ms >= 0) {
            current.emplace(pid, Counter{row.started, *row.cpu_ms});
            const auto prior = counters_.find(pid);
            if (prior == counters_.end() || prior->second.started != row.started || prior->second.cpu_ms > *row.cpu_ms)
                comparable = false;
            else delta += *row.cpu_ms - prior->second.cpu_ms;
        } else comparable = false;
        if (const auto it = children.find(pid); it != children.end())
            pending.insert(pending.end(), it->second.begin(), it->second.end());
    }
    Sample sample{rss, std::nullopt, seen.size()};
    if (comparable && current.size() == counters_.size() && std::isfinite(delta))
        sample.cpu_percent = percent(delta / (static_cast<double>(at - *previous_time_) * cpu_count));

    if (!rss) history_.clear();
    else {
        if (history_.size() == capacity_) history_.erase(history_.begin());
        history_.push_back({at, *rss});
    }
    root_ = root;
    started_ = started;
    previous_time_ = at;
    cores_ = cpu_count;
    counters_ = std::move(current);
    return sample;
}

Trend detect_leak(std::vector<Point> points, Millis window_ms, double threshold, std::size_t min_samples,
                  std::optional<Millis> min_span) {
    Trend result;
    if (points.empty() || window_ms <= 0 || !std::isfinite(threshold) || threshold <= 0) return result;
    std::stable_sort(points.begin(), points.end(), [](Point a, Point b) { return a.at < b.at; });
    if (points.front().at < 0) return result;
    const auto since = points.back().at - window_ms;
    std::erase_if(points, [since](Point p) { return p.at < since; });
    result.samples = points.size();
    if (points.size() < std::max<std::size_t>(2, min_samples)) return result;
    const auto span = points.back().at - points.front().at;
    if (span <= 0 || span < min_span.value_or(window_ms / 2 + window_ms % 2)) return result;

    // Center times and RSS to keep regression stable for large timestamps and flat series.
    double mean_x = 0, mean_y = 0, variance = 0, covariance = 0;
    std::size_t non_decreasing = 0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const double x = static_cast<double>(points[i].at - points.front().at);
        const double y = static_cast<double>(points[i].rss);
        const double dx = x - mean_x;
        mean_x += dx / static_cast<double>(i + 1);
        mean_y += (y - mean_y) / static_cast<double>(i + 1);
        variance += dx * (x - mean_x);
        covariance += dx * (y - mean_y);
        if (i && points[i].rss >= points[i - 1].rss) ++non_decreasing;
    }
    if (variance <= 0) return result;
    const double slope = covariance / variance * 3600000.0;
    const double ratio = static_cast<double>(non_decreasing) / static_cast<double>(points.size() - 1);
    result.bytes_per_hour = slope;
    result.non_decreasing = ratio;
    const bool grew = static_cast<double>(points.back().rss) >= static_cast<double>(points.front().rss) * 1.15;
    if (slope >= threshold && ratio >= 0.6 && grew) result.verdict = Verdict::leaking;
    else if (slope >= threshold * 0.5 && ratio >= 0.5) result.verdict = Verdict::suspect;
    else result.verdict = Verdict::ok;
    return result;
}

} // namespace excubitor::memory
