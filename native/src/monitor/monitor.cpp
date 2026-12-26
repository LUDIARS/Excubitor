// Domain: scanner
#include "monitor/monitor.hpp"

#include "common/json_fields.hpp"

#include <lapilli/http/client.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <thread>

namespace excubitor::monitor {

using lapilli::Json;

namespace {
#ifdef _WIN32
constexpr bool kWindows = true;
#else
constexpr bool kWindows = false;
#endif
constexpr const char* kHealthLogger = "excubitor.scanner.health";
constexpr const char* kInventoryLogger = "excubitor.scanner.inventory";

StateByCode states_by_code(db::SharedDatabase& database) {
    const auto rows = database.with([](db::Database& db) {
        return db.all(R"SQL(
            SELECT s.code, si.state FROM services s LEFT JOIN service_instances si ON si.service_id = s.id WHERE s.is_active = 1
        )SQL");
    });
    StateByCode states;
    for (const auto& row : rows) states[db::as_text(row[0]).value_or("")] = db::as_text(row[1]).value_or("unknown");
    return states;
}
} // namespace

double monitor_setting(const Json& catalog, const char* key, double fallback) {
    const Json* monitor = fields::member(catalog, "monitor");
    return monitor == nullptr ? fallback : fields::number(*monitor, key).value_or(fallback);
}

Json HealthRound::push_json() const {
    Json body = Json::object();
    body["startedAt"] = started_at;
    body["completedAt"] = completed_at;
    body["intervalMs"] = interval_ms;
    Json rows = Json::object();
    for (const auto& [code, result] : results) {
        Json row = Json::object();
        row["ok"] = result.ok;
        row["reason"] = result.reason;
        row["detail"] = fields::or_null(result.detail);
        row["reportedVersion"] = fields::or_null(result.reported_version);
        rows[code] = std::move(row);
    }
    body["results"] = std::move(rows);
    return body;
}

Monitor::Monitor(MonitorOptions options)
    : options_(std::move(options)),
      database_(options_.db_path),
      read_database_(options_.db_path),
      processes_(options_.now_ms),
      ports_({options_.catalog, [this] { return states_by_code(read_database_); },
              [this] {
                  // The names come from the shared process list when it is fresh.
                  const auto raw = process::raw_listeners();
                  std::map<long long, std::string> names;
                  if (const auto snapshot = processes_.fresh()) names = process_names_of(*snapshot);
                  else if (!raw.empty()) names = process::process_names().value_or(names);
                  std::erase_if(names, [](const auto& entry) { return entry.first <= 0; });
                  return process::group_listeners(raw, names);
              },
              [this](const std::string& error) { options_.log("excubitor.ports.cache", 40, "port report refresh failed", Json{{"err", error}}); },
              std::chrono::milliseconds(options_.port_report_ms)}),
      downtime_(read_database_, options_.now_ms) {
    use_catalog(*options_.catalog());
}

Monitor::~Monitor() { stop(); }

void Monitor::use_catalog(const Json& catalog) {
    const ResolvedEndpoint resolved = resolve_engine_endpoint(catalog, *options_.env, kWindows);
    const std::string seen = resolved.endpoint.describe() + "\n" + resolved.invalid.value_or("");
    {
        std::lock_guard lock(mutex_);
        docker_ = resolved.endpoint;
        if (docker_seen_ == seen) return;
        docker_seen_ = seen;
    }
    Json fields = Json::object();
    if (resolved.invalid) fields["invalid"] = *resolved.invalid;
    fields["endpoint"] = resolved.endpoint.describe();
    options_.log("excubitor.backend", resolved.invalid ? 40 : 30,
                 resolved.invalid ? "unparsable docker host; falling back to default docker engine endpoint" : "docker engine endpoint", fields);
}

EngineEndpoint Monitor::docker_endpoint() const {
    std::lock_guard lock(mutex_);
    return docker_;
}

std::shared_ptr<const HealthRound> Monitor::health() const {
    std::lock_guard lock(mutex_);
    return round_;
}

void Monitor::sample_processes() {
    auto processes = list_processes();
    if (!processes) {
        options_.log("excubitor.process-snapshot", 40, "process snapshot collection failed; keeping previous snapshot", Json::object());
        return;
    }
    options_.push("process-snapshot", process_snapshot_push_json(*processes_.publish(std::move(*processes))));
}

std::optional<std::set<std::string>> Monitor::images() {
    if (const auto snapshot = processes_.fresh()) return images_of(*snapshot);
    const auto names = process::process_names();
    if (!names) return std::nullopt;
    std::set<std::string> images;
    for (const auto& [pid, name] : *names) images.insert(lapilli::text::ascii_lower(name));
    return images;
}

void Monitor::run_health_round() {
    const auto catalog = options_.catalog();
    const Json& services = fields::list(*catalog, "services");
    HealthRound round;
    round.started_at = options_.now_ms();
    round.interval_ms = static_cast<long long>(monitor_setting(*catalog, "health_interval_sec", 60) * 1000);

    const bool scans_host = std::any_of(services.begin(), services.end(),
                                        [](const Json& service) { return !fields::text_or_empty(service, "process_match").empty(); });
    if (scans_host) {
        const auto running = images();
        if (running) write_host_scan(database_, services, *running);
        else options_.log("excubitor.host-process", 40, "host process listing unavailable — skip host scan", Json::object());
    }

    const std::size_t concurrency = static_cast<std::size_t>(std::max(1.0, monitor_setting(*catalog, "probe_concurrency", 8)));
    const ProbeDeps probe{[] { return process::raw_listeners(); }, [this] { return images(); }};
    const auto check = [&](const Json& wanted) {
        HealthResults results = probe_services(wanted, read_health_observations(wanted, probe), concurrency);
        std::vector<std::string> owned;
        for (const Json& service : wanted) {
            const std::string code = fields::text_or_empty(service, "code");
            if (needs_ownership_check(service) && results[code].ok) owned.push_back(code);
        }
        if (owned.empty()) return results;
        const auto listeners = process::group_listeners(process::raw_listeners(), {});
        const auto pids = recorded_pids(database_, owned);
        for (const Json& service : wanted) {
            const std::string code = fields::text_or_empty(service, "code");
            const auto pid = pids.find(code);
            if (pid != pids.end()) results[code] = verify_native_ownership(service, results[code], listeners, pid->second);
        }
        return results;
    };
    round.results = check(services);

    // Many services lost in one round points at this PC or the watcher: look again before it counts.
    const std::vector<std::string> dropped = mass_drop(last_seen_up(database_), round.results);
    if (!dropped.empty()) {
        for (auto waited = std::chrono::milliseconds(0); waited < options_.recheck_delay && !stopping_; waited += std::chrono::milliseconds(100)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (stopping_) return;
        Json again = Json::array();
        for (const Json& service : services) {
            if (std::find(dropped.begin(), dropped.end(), fields::text_or_empty(service, "code")) != dropped.end()) again.push_back(service);
        }
        std::size_t still_down = 0;
        for (auto& [code, result] : check(again)) {
            if (!result.ok) ++still_down;
            round.results[code] = std::move(result);
        }
        options_.log(kHealthLogger, 40, "many services failed in the same check; checked again",
                     Json{{"dropped", dropped.size()}, {"still_down", still_down}});
    }

    const long long now = options_.now_ms();
    const auto heartbeat = static_cast<long long>(monitor_setting(*catalog, "liveness_heartbeat_sec", 300) * 1000);
    const auto changes = write_health_states(database_, services, round.results, now, heartbeat);
    if (!changes.empty()) {
        Json changed = Json::array();
        for (const HealthChange& change : changes) changed.push_back(change.code + (change.up ? ":up" : ":down"));
        options_.log("excubitor.health-state", 30, "health scan observed state changes", Json{{"changed", changed}});
    }
    round.completed_at = options_.now_ms();
    const auto published = std::make_shared<const HealthRound>(std::move(round));
    {
        std::lock_guard lock(mutex_);
        round_ = published;
    }
    options_.push("health", published->push_json());
    process_downtime_alerts(database_, services, published->results, options_.now_ms(),
                            {options_.discord,
                             [](const std::string& url, const std::string& content) {
                                 daily::send_discord_webhook(url, content, [](const auto& request) { return lapilli::http::fetch(request); });
                             },
                             [this](int level, const std::string& message, const Json& fields) {
                                 options_.log("excubitor.downtime-alert", level, message, fields);
                             }});
}

void Monitor::push_all() {
    if (const auto snapshot = processes_.fresh()) options_.push("process-snapshot", process_snapshot_push_json(*snapshot));
    if (const auto round = health()) options_.push("health", round->push_json());
}

void Monitor::start() {
    if (health_task_) return;
    const auto failure = [this](const char* logger, const char* message) {
        return [this, logger, message](const std::string& error) { options_.log(logger, 40, message, Json{{"err", error}}); };
    };
    const auto every = [this](const char* key, double fallback) {
        return [this, key, fallback] {
            return std::chrono::milliseconds(static_cast<long long>(monitor_setting(*options_.catalog(), key, fallback) * 1000));
        };
    };
    process_task_ = std::make_unique<PeriodicTask>(PeriodicOptions{
        [this] { sample_processes(); }, [] { return std::chrono::milliseconds(kProcessSnapshotIntervalMs); },
        failure("excubitor.process-snapshot", "process snapshot collection failed"), {}});
    health_task_ = std::make_unique<PeriodicTask>(PeriodicOptions{[this] { run_health_round(); }, every("health_interval_sec", 60),
                                                                  failure(kHealthLogger, "health pass failed"), {}});
    inventory_task_ = std::make_unique<PeriodicTask>(PeriodicOptions{
        [this] {
            run_inventory_pass(database_, *options_.catalog(), inventory_deps());
        },
        every("inventory_interval_sec", 300), failure(kInventoryLogger, "inventory pass failed"), {}});
    static constexpr std::chrono::milliseconds kOnDemand = std::chrono::hours(24 * 365);
    docker_task_ = std::make_unique<PeriodicTask>(PeriodicOptions{
        [this] {
            GitInventory git;
            sync_docker_instances(database_, *options_.catalog(), git, inventory_deps());
        },
        [] { return kOnDemand; }, failure(kInventoryLogger, "post-control docker sync failed"), kOnDemand});
    process_task_->start();
    health_task_->start();
    inventory_task_->start();
    docker_task_->start();
    ports_.start();
}

InventoryDeps Monitor::inventory_deps() {
    return {options_.root, options_.hostname, [this] { return docker_endpoint(); }, options_.new_id, options_.excubitor_disk_version,
            [this](int level, const std::string& message, const Json& fields) { options_.log(kInventoryLogger, level, message, fields); }};
}

void Monitor::sync_docker_soon() {
    if (docker_task_) docker_task_->wake();
}

void Monitor::stop() {
    stopping_ = true;
    if (process_task_) process_task_->stop();
    if (health_task_) health_task_->stop();
    if (inventory_task_) inventory_task_->stop();
    if (docker_task_) docker_task_->stop();
    ports_.stop();
}

} // namespace excubitor::monitor
