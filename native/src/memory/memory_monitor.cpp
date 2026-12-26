// Domain: resource-monitoring
#include "memory/memory_monitor.hpp"

#include "common/json_fields.hpp"
#include "process/port_rules.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cmath>
#include <thread>

namespace excubitor::memory {
namespace {

using lapilli::Json;
using lapilli::js_math::js_round;
using lapilli::js_math::js_to_fixed;

constexpr double kMiB = 1024 * 1024;

double setting(const Json* section, const char* key, double fallback) {
    return section == nullptr ? fallback : fields::number(*section, key).value_or(fallback);
}
bool enabled(const Json* section) { return section == nullptr || fields::boolean(*section, "enabled").value_or(true); }

/** memory_monitor of the catalog, and one section of it. */
const Json* config_of(const Json& catalog) { return fields::member(catalog, "memory_monitor"); }
const Json* section_of(const Json& catalog, const char* name) {
    const Json* config = config_of(catalog);
    return config == nullptr ? nullptr : fields::member(*config, name);
}

bool is_docker(const Json& service) {
    const std::string runtime = fields::text_or_empty(service, "runtime");
    return runtime == "docker" || runtime == "docker-compose";
}

std::string span_text(double ms) { return lapilli::json::number_to_js_string(js_round(ms / 60000)); }

std::string leak_summary(const std::string& label, const LeakResult& leak) {
    return "[memory-leak] " + label + " RSS +" + js_to_fixed(leak.slope_bytes_per_hour / kMiB, 1) + "MB/h (" +
           js_to_fixed(leak.baseline_bytes.value_or(0) / kMiB, 0) + "→" + js_to_fixed(leak.latest_bytes.value_or(0) / kMiB, 0) + "MiB) over " +
           span_text(leak.span_ms) + "min, " + js_to_fixed(leak.monotonic_ratio * 100, 0) + "% monotonic";
}

std::string busy_summary(const std::string& label, const BusyResult& busy, double threshold_pct) {
    const auto text = [](double value) { return lapilli::json::number_to_js_string(value); };
    return "[cpu-high] " + label + " CPU " + text(busy.average_pct) + "%平均 / " + text(busy.maximum_pct) + "%最大 (≥" + text(threshold_pct) + "% が " +
           js_to_fixed(busy.high_ratio * 100, 0) + "% 継続, " + span_text(busy.span_ms) + "min/" + std::to_string(busy.samples) + "サンプル)";
}

/** The start of a window, not before the service itself started. */
double window_start(long long now, double window_ms, const RunningInstance* instance) {
    const double from = static_cast<double>(now) - window_ms;
    return instance == nullptr ? from : std::max(from, static_cast<double>(instance->started_at.value_or(0)));
}

} // namespace

std::string primary_source(const Json& service) { return is_docker(service) ? "docker" : "process"; }

bool memory_watched(const Json& service) { return enabled(fields::member(service, "memory")); }

LeakOptions service_leak_options(const Json& service) {
    const Json* memory = fields::member(service, "memory");
    return {setting(memory, "leak_window_min", 60) * 60000, setting(memory, "leak_threshold_mb_per_hr", 50) * kMiB};
}

LeakOptions wsl_leak_options(const Json& catalog) {
    const Json* wsl = section_of(catalog, "wsl");
    return {setting(wsl, "leak_window_min", 120) * 60000, setting(wsl, "leak_threshold_mb_per_hr", 200) * kMiB};
}

std::optional<Json> fetch_metrics(const std::string& url) {
    lapilli::http::ClientRequest request;
    request.url = url;
    request.redirect = lapilli::http::RedirectMode::follow;
    request.timeout = std::chrono::seconds(4);
    request.connect_timeout = request.timeout;
    const auto response = lapilli::http::try_fetch(request);
    if (!response || !response->ok()) return std::nullopt;
    auto body = lapilli::json::try_parse(lapilli::text::sanitize_utf8(response->body));
    return body && body->is_object() ? std::move(body) : std::nullopt;
}

std::optional<Sample> metrics_sample(const Json& answer) {
    const Json* nested = fields::member(answer, "memory");
    const Json& source = nested != nullptr && nested->is_structured() ? *nested : answer;
    Sample sample;
    sample.source = "metrics";
    sample.rss_bytes = fields::number(source, "rss");
    sample.heap_used_bytes = fields::number(source, "heapUsed");
    sample.heap_total_bytes = fields::number(source, "heapTotal");
    sample.external_bytes = fields::number(source, "external");
    sample.array_buffers_bytes = fields::number(source, "arrayBuffers");
    if (!sample.rss_bytes && !sample.heap_used_bytes && !sample.heap_total_bytes && !sample.external_bytes && !sample.array_buffers_bytes) return std::nullopt;
    return sample;
}

MemoryMonitor::MemoryMonitor(MemoryMonitorOptions options)
    : options_(std::move(options)),
      database_(options_.db_path),
      wsl_({options_.wsl, options_.now_ms, [this](int level, const std::string& message, const Json& fields) { options_.log("excubitor.memory.wsl", level, message, fields); }}) {}

MemoryMonitor::~MemoryMonitor() { stop(); }

void MemoryMonitor::start() {
    if (task_) return;
    monitor::PeriodicOptions options;
    options.run = [this] { run_round(); };
    options.interval = [this] {
        const auto catalog = options_.catalog();
        return std::chrono::milliseconds(static_cast<long long>(std::max(10000.0, setting(config_of(*catalog), "interval_sec", 60) * 1000)));
    };
    options.on_error = [this](const std::string& error) { options_.log("excubitor.memory.loop", 40, "memory collect failed", Json{{"err", error}}); };
    // The first process list needs a moment.
    options.initial_delay = std::chrono::seconds(5);
    task_ = std::make_unique<monitor::PeriodicTask>(std::move(options));
    task_->start();
}

void MemoryMonitor::stop() {
    if (task_) task_->stop();
}

void MemoryMonitor::run_round() {
    const auto catalog = options_.catalog();
    if (!enabled(config_of(*catalog))) return;
    try {
        const auto running = running_instances(database_);
        sample(*catalog, running);
        const double keep_hours = setting(config_of(*catalog), "retention_hours", 48);
        prune_samples(database_, options_.now_ms() - static_cast<long long>(keep_hours * 3600000));
        raise_leaks(*catalog, running);
        raise_busy(*catalog, running);
    } catch (const std::exception& error) {
        options_.log("excubitor.memory.loop", 40, "memory collect failed", Json{{"err", error.what()}});
    }
    try {
        evaluate_resources(*catalog);
    } catch (const std::exception& error) {
        options_.log("excubitor.memory.loop", 40, "resource alert evaluation failed", Json{{"err", error.what()}});
    }
    push();
}

std::vector<Sample> MemoryMonitor::sample_service(const Json& service, const RunningInstance& instance, const monitor::ProcessSnapshot* processes,
                                                  const std::optional<std::map<std::string, monitor::DockerStat>>& docker, int cpus) {
    std::vector<Sample> samples;
    const std::string code = fields::text_or_empty(service, "code");
    if (is_docker(service)) {
        for (const Json& name : fields::list(service, "container_names")) {
            if (!docker || !name.is_string()) break;
            const auto found = docker->find(name.get<std::string>());
            if (found == docker->end()) continue;
            const monitor::DockerStat& stat = found->second;
            Sample sample;
            sample.source = "docker";
            sample.rss_bytes = stat.used_bytes;
            sample.cpu_pct = stat.cpu_percent;
            sample.detail = Json{{"container", name}, {"limitBytes", fields::or_null(stat.limit_bytes)}, {"percent", fields::or_null(stat.percent)}};
            samples.push_back(std::move(sample));
        }
    } else if (process::is_local_process_runtime(fields::text_or_empty(service, "runtime")) && processes != nullptr && instance.pid) {
        const auto tree = monitor::sum_tree(processes->processes, *instance.pid);
        Sample sample;
        sample.source = "process";
        sample.rss_bytes = tree.rss_bytes;
        sample.pid = instance.pid;
        sample.detail = Json{{"procCount", tree.process_count}};
        if (tree.cpu_ms) {
            // Between the moments the process list was read, not the ones of these rounds.
            const CpuMark now{*tree.cpu_ms, static_cast<double>(processes->sampled_at), *instance.pid};
            if (const auto before = cpu_marks_.find(code); before != cpu_marks_.end()) sample.cpu_pct = cpu_pct_from(before->second, now, cpus);
            cpu_marks_[code] = now;
        }
        samples.push_back(std::move(sample));
    }
    const Json* memory = fields::member(service, "memory");
    if (const std::string url = memory == nullptr ? "" : fields::text_or_empty(*memory, "metrics_url"); !url.empty()) {
        const auto answer = options_.metrics(url);
        if (auto sample = answer ? metrics_sample(*answer) : std::nullopt) samples.push_back(std::move(*sample));
    }
    for (Sample& sample : samples) {
        sample.kind = "service";
        sample.key = code;
        sample.instance_id = instance.instance_id;
    }
    return samples;
}

void MemoryMonitor::sample(const Json& catalog, const std::map<std::string, RunningInstance>& running) {
    const Json& services = fields::list(catalog, "services");
    const auto runs = [&running](const Json& service) { return running.find(fields::text_or_empty(service, "code")); };
    const bool needs_docker =
        std::any_of(services.begin(), services.end(), [&](const Json& service) { return is_docker(service) && runs(service) != running.end(); });
    const auto docker = needs_docker ? options_.docker_stats() : std::nullopt;
    const auto processes = options_.processes();
    const int cpus = cpu_count();
    const auto cpu_before = cpu_times();
    const auto cpu_read = std::chrono::steady_clock::now();

    std::vector<Sample> samples;
    for (const Json& service : services) {
        const auto instance = runs(service);
        if (!memory_watched(service) || instance == running.end()) continue;
        auto own = sample_service(service, instance->second, processes.get(), docker, cpus);
        samples.insert(samples.end(), std::make_move_iterator(own.begin()), std::make_move_iterator(own.end()));
    }

    const Json* wsl = section_of(catalog, "wsl");
    if (options_.wsl && enabled(wsl)) {
        std::vector<std::string> distros;
        if (wsl != nullptr) {
            for (const Json& name : fields::list(*wsl, "distros")) distros.push_back(name.get<std::string>());
        }
        for (WslSample& found : wsl_.sample(distros, processes ? &processes->processes : nullptr)) {
            Sample sample;
            sample.kind = "wsl";
            sample.key = std::move(found.key);
            sample.source = "wsl";
            sample.rss_bytes = found.rss_bytes;
            sample.cpu_pct = found.cpu_pct;
            sample.detail = std::move(found.detail);
            samples.push_back(std::move(sample));
        }
    }

    // The whole machine, over at least 200 ms.
    std::this_thread::sleep_until(cpu_read + std::chrono::milliseconds(200));
    const auto cpu_after = cpu_times();
    const MachineMemory memory = machine_memory();
    Sample host;
    host.kind = "host";
    host.key = "host";
    host.source = "host";
    host.rss_bytes = memory.total_bytes - memory.free_bytes;
    if (cpu_before && cpu_after) host.cpu_pct = cpu_busy_pct(*cpu_before, *cpu_after);
    host.detail = Json{{"totalMemBytes", memory.total_bytes}, {"freeMemBytes", memory.free_bytes}, {"cpuCount", cpus}};
    samples.push_back(std::move(host));
    insert_samples(database_, samples, options_.now_ms());
}

void MemoryMonitor::raise_leaks(const Json& catalog, const std::map<std::string, RunningInstance>& running) {
    const long long now = options_.now_ms();
    const auto check = [&](const std::string& label, SeriesQuery query, const LeakOptions& options) {
        const auto leak = detect_leak(points_of(query_series(database_, query), "rss"), options);
        if (leak.verdict == "leaking") raise_task(database_, query.instance_id, "[memory-leak] " + label, leak_summary(label, leak), options_.new_id());
    };
    for (const Json& service : fields::list(catalog, "services")) {
        const std::string code = fields::text_or_empty(service, "code");
        const auto instance = running.find(code);
        if (!memory_watched(service) || instance == running.end()) continue;
        const LeakOptions options = service_leak_options(service);
        check(code, {"service", code, window_start(now, options.window_ms, &instance->second), primary_source(service), instance->second.instance_id}, options);
    }
    if (!enabled(section_of(catalog, "wsl"))) return;
    const LeakOptions options = wsl_leak_options(catalog);
    const double since = window_start(now, options.window_ms, nullptr);
    for (const auto& key : wsl_targets(database_, static_cast<long long>(since))) check("wsl:" + key, {"wsl", key, since, "wsl", std::nullopt}, options);
}

void MemoryMonitor::raise_busy(const Json& catalog, const std::map<std::string, RunningInstance>& running) {
    const Json* alert = section_of(catalog, "cpu_alert");
    if (!enabled(alert)) return;
    const long long now = options_.now_ms();
    BusyOptions common{setting(alert, "window_min", 15) * 60000, setting(alert, "threshold_pct", 85), setting(alert, "sustained_ratio", 0.8),
                       setting(alert, "min_samples", 8)};
    const auto check = [&](const std::string& label, const SeriesQuery& query, const BusyOptions& options) {
        const auto busy = detect_sustained(points_of(query_series(database_, query), "cpu"), options);
        if (busy.verdict == "high") raise_task(database_, query.instance_id, "[cpu-high] " + label, busy_summary(label, busy, options.threshold_pct), options_.new_id());
    };
    for (const Json& service : fields::list(catalog, "services")) {
        const std::string code = fields::text_or_empty(service, "code");
        const auto instance = running.find(code);
        if (!memory_watched(service) || instance == running.end()) continue;
        const Json* memory = fields::member(service, "memory");
        BusyOptions options = common;
        options.threshold_pct = setting(memory, "cpu_threshold_pct", common.threshold_pct);
        options.window_ms = setting(memory, "cpu_window_min", common.window_ms / 60000) * 60000;
        check(code, {"service", code, window_start(now, options.window_ms, &instance->second), primary_source(service), instance->second.instance_id}, options);
    }
    const double since = window_start(now, common.window_ms, nullptr);
    check("host", {"host", "host", since, "host", std::nullopt}, common);
    if (!enabled(section_of(catalog, "wsl"))) return;
    for (const auto& key : wsl_targets(database_, static_cast<long long>(since))) {
        // The virtual machine's process has no CPU value here.
        if (key != "vmmem") check("wsl:" + key, {"wsl", key, since, "wsl", std::nullopt}, common);
    }
}

void MemoryMonitor::evaluate_resources(const Json& catalog) {
    const Json* config = section_of(catalog, "resource_alert");
    const Json* cpu = section_of(catalog, "cpu_alert");
    const long long now = options_.now_ms();
    std::vector<ResourceAlert> alerts;
    if (enabled(config)) {
        ResourceRules rules;
        rules.disk_free_warn_pct = setting(config, "disk_free_warn_pct", 10);
        rules.disk_free_critical_pct = setting(config, "disk_free_critical_pct", 5);
        rules.memory_warn_pct = setting(config, "memory_warn_pct", 90);
        rules.memory_critical_pct = setting(config, "memory_critical_pct", 97);
        rules.memory_window_ms = setting(config, "memory_window_min", 10) * 60000;
        rules.cpu_threshold_pct = setting(cpu, "threshold_pct", 85);
        rules.cpu_window_ms = setting(cpu, "window_min", 15) * 60000;
        rules.sustained_ratio = setting(cpu, "sustained_ratio", 0.8);
        rules.min_samples = setting(cpu, "min_samples", 8);
        if (const MachineMemory memory = machine_memory(); memory.total_bytes > 0) {
            const double used = 1 - std::min(memory.free_bytes, memory.total_bytes) / memory.total_bytes;
            memory_pct_.push_back({static_cast<double>(now), js_round(used * 1000) / 10});
        }
        const double keep_since = static_cast<double>(now) - std::max(rules.memory_window_ms, rules.cpu_window_ms);
        std::erase_if(memory_pct_, [keep_since](const Point& point) { return point.t < keep_since; });
        std::vector<std::string> disks;
        if (config != nullptr) {
            for (const Json& path : fields::list(*config, "disk_paths")) disks.push_back(path.get<std::string>());
        }
        const Json series = query_series(database_, {"host", "host", static_cast<double>(now) - rules.cpu_window_ms, "host", std::nullopt});
        alerts = evaluate_resource_alerts(disk_usage(disks.empty() ? options_.default_disks : disks), memory_pct_, points_of(series, "cpu"), rules);
    } else memory_pct_.clear();

    std::lock_guard lock(mutex_);
    for (ResourceAlert& alert : alerts) {
        const auto before = std::find_if(alerts_.begin(), alerts_.end(), [&alert](const ResourceAlert& other) { return other.key == alert.key; });
        alert.since = before == alerts_.end() ? now : before->since;
    }
    alerts_ = std::move(alerts);
    evaluated_at_ = now;
}

Json MemoryMonitor::resource_alerts() const {
    std::lock_guard lock(mutex_);
    Json alerts = Json::array();
    for (const ResourceAlert& alert : alerts_) alerts.push_back(alert.to_json());
    return Json{{"alerts", std::move(alerts)}, {"evaluated_at", fields::or_null(evaluated_at_)}};
}

void MemoryMonitor::push() {
    const Json document = resource_alerts();
    if (!document["evaluated_at"].is_null()) options_.push(document);
}

} // namespace excubitor::memory
