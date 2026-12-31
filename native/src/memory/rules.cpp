// Domain: resource-monitoring
#include "memory/rules.hpp"

#include "common/json_fields.hpp"
#include "common/narrow.hpp"

#include <lapilli/js_math.hpp>

#include <algorithm>
#include <cmath>

namespace excubitor::memory {
namespace {

using lapilli::Json;
using lapilli::js_math::js_round;

constexpr double kHourMs = 3600000;

double one_decimal(double value) { return js_round(value * 10) / 10; }
std::string text_of(double value) { return lapilli::json::number_to_js_string(value); }
std::string minutes(double ms) { return text_of(js_round(ms / 60000)); }
std::string gib(double bytes) { return text_of(one_decimal(bytes / (1024.0 * 1024 * 1024))) + " GiB"; }

/** The samples of the last window, by time. */
std::vector<Point> window_of(std::vector<Point> points, double window_ms) {
    std::erase_if(points, [](const Point& point) { return !std::isfinite(point.t) || !std::isfinite(point.value); });
    std::stable_sort(points.begin(), points.end(), [](const Point& a, const Point& b) { return a.t < b.t; });
    if (points.empty()) return points;
    const double from = points.back().t - window_ms;
    std::erase_if(points, [from](const Point& point) { return point.t < from; });
    return points;
}

/** leastSquaresSlopePerHour */
double slope_per_hour(const std::vector<Point>& points) {
    const double count = static_cast<double>(points.size());
    double sum_x = 0;
    double sum_y = 0;
    double sum_xy = 0;
    double sum_xx = 0;
    for (const Point& point : points) {
        const double x = point.t - points.front().t;
        sum_x += x;
        sum_y += point.value;
        sum_xy += x * point.value;
        sum_xx += x * x;
    }
    const double denominator = count * sum_xx - sum_x * sum_x;
    return denominator == 0 ? 0 : (count * sum_xy - sum_x * sum_y) / denominator * kHourMs;
}

double non_decreasing_ratio(const std::vector<Point>& points) {
    if (points.size() < 2) return 0;
    double kept = 0;
    for (std::size_t i = 1; i < points.size(); ++i) kept += points[i].value - points[i - 1].value >= 0 ? 1 : 0;
    return kept / static_cast<double>(points.size() - 1);
}

} // namespace

Json LeakResult::to_json() const {
    Json out = Json::object();
    out["verdict"] = verdict;
    out["slopeBytesPerHour"] = slope_bytes_per_hour;
    out["monotonicRatio"] = monotonic_ratio;
    out["baselineBytes"] = fields::or_null(baseline_bytes);
    out["latestBytes"] = fields::or_null(latest_bytes);
    out["samples"] = samples;
    out["spanMs"] = span_ms;
    return out;
}

LeakResult detect_leak(std::vector<Point> rss, const LeakOptions& options) {
    constexpr std::size_t kMinSamples = 8;
    const auto points = window_of(std::move(rss), options.window_ms);
    LeakResult result;
    result.samples = narrow<int>(points.size());
    if (points.size() < kMinSamples) return result;
    result.span_ms = points.back().t - points.front().t;
    result.baseline_bytes = points.front().value;
    result.latest_bytes = points.back().value;
    if (result.span_ms < options.window_ms / 2) return result;
    result.slope_bytes_per_hour = slope_per_hour(points);
    result.monotonic_ratio = non_decreasing_ratio(points);
    const bool grew = *result.latest_bytes >= *result.baseline_bytes * 1.15;
    if (result.slope_bytes_per_hour >= options.threshold_bytes_per_hour && result.monotonic_ratio >= 0.6 && grew) result.verdict = "leaking";
    else if (result.slope_bytes_per_hour >= options.threshold_bytes_per_hour * 0.5 && result.monotonic_ratio >= 0.5) result.verdict = "suspect";
    else result.verdict = "ok";
    return result;
}

BusyResult detect_sustained(std::vector<Point> pct, const BusyOptions& options) {
    const auto points = window_of(std::move(pct), options.window_ms);
    BusyResult result;
    result.samples = narrow<int>(points.size());
    if (points.empty() || static_cast<double>(points.size()) < options.min_samples) return result;
    result.span_ms = points.back().t - points.front().t;
    if (result.span_ms < options.window_ms / 2) return result;
    double high = 0;
    double sum = 0;
    double maximum = 0;
    for (const Point& point : points) {
        if (point.value >= options.threshold_pct) ++high;
        sum += point.value;
        maximum = std::max(maximum, point.value);
    }
    const double count = static_cast<double>(points.size());
    result.high_ratio = high / count;
    result.average_pct = one_decimal(sum / count);
    result.maximum_pct = one_decimal(maximum);
    result.verdict = result.high_ratio >= options.sustained_ratio ? "high" : "ok";
    return result;
}

std::optional<double> cpu_pct_from(const CpuMark& before, const CpuMark& now, int cpu_count) {
    const double wall = now.at_ms - before.at_ms;
    const double cpu = now.cpu_ms - before.cpu_ms;
    if (before.pid != now.pid || wall <= 0 || cpu < 0 || cpu_count <= 0) return std::nullopt;
    return one_decimal(std::clamp(cpu / (wall * cpu_count) * 100, 0.0, 100.0));
}

Json ResourceAlert::to_json() const {
    Json out = Json::object();
    out["key"] = key;
    out["kind"] = kind;
    out["level"] = level;
    out["message"] = message;
    out["value_pct"] = value_pct;
    out["threshold_pct"] = threshold_pct;
    out["since"] = since;
    return out;
}

std::vector<ResourceAlert> evaluate_resource_alerts(const std::vector<DiskUsage>& disks, const std::vector<Point>& memory_pct,
                                                    const std::vector<Point>& cpu_pct, const ResourceRules& rules) {
    std::vector<ResourceAlert> alerts;
    for (const DiskUsage& disk : disks) {
        if (!(disk.total_bytes > 0)) continue;
        const double free = one_decimal(disk.free_bytes / disk.total_bytes * 100);
        if (free >= rules.disk_free_warn_pct) continue;
        const bool critical = free < rules.disk_free_critical_pct;
        alerts.push_back({"disk:" + disk.path, "disk", critical ? "critical" : "warn",
                          "ストレージ残り " + text_of(free) + "% (" + gib(disk.free_bytes) + " / " + gib(disk.total_bytes) + ") " + disk.path, free,
                          critical ? rules.disk_free_critical_pct : rules.disk_free_warn_pct});
    }
    const BusyResult memory = detect_sustained(memory_pct, {rules.memory_window_ms, rules.memory_warn_pct, rules.sustained_ratio, rules.min_samples});
    if (memory.verdict == "high") {
        const bool critical = memory.average_pct >= rules.memory_critical_pct;
        alerts.push_back({"memory", "memory", critical ? "critical" : "warn",
                          "メモリ使用率 平均 " + text_of(memory.average_pct) + "% / 最大 " + text_of(memory.maximum_pct) + "% (" +
                              minutes(rules.memory_window_ms) + " 分間)",
                          memory.average_pct, critical ? rules.memory_critical_pct : rules.memory_warn_pct});
    }
    const BusyResult cpu = detect_sustained(cpu_pct, {rules.cpu_window_ms, rules.cpu_threshold_pct, rules.sustained_ratio, rules.min_samples});
    if (cpu.verdict == "high") {
        alerts.push_back({"cpu", "cpu", "warn",
                          "CPU 使用率 平均 " + text_of(cpu.average_pct) + "% / 最大 " + text_of(cpu.maximum_pct) + "% (" + minutes(rules.cpu_window_ms) +
                              " 分間の " + text_of(js_round(cpu.high_ratio * 100)) + "% が " + text_of(rules.cpu_threshold_pct) + "% 以上)",
                          cpu.average_pct, rules.cpu_threshold_pct});
    }
    return alerts;
}

} // namespace excubitor::memory
