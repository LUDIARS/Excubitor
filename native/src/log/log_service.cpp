// Domain: logging
#include "log/log_service.hpp"

#include "common/json_fields.hpp"
#include "log/parquet_compactor.hpp"
#include "log/vestigium.hpp"

namespace excubitor::log {
namespace {

using lapilli::Json;

/** catalog.<section>.<key>, which the schema fills in; `fallback` before the first catalog. */
double setting(const Json& catalog, const char* section, const char* key, double fallback) {
    const Json* values = fields::member(catalog, section);
    return values == nullptr ? fallback : fields::number(*values, key).value_or(fallback);
}

} // namespace

LogService::LogService(LogServiceOptions options) : options_(std::move(options)), logs_root_(shared_logs_root(*options_.env, options_.root)) {}

LogService::~LogService() { stop(); }

const DuckDbLibrary& LogService::duckdb() {
    std::lock_guard lock(duckdb_mutex_);
    if (!duckdb_) duckdb_ = std::make_unique<DuckDbLibrary>(DuckDbLibrary::candidates(*options_.env, options_.root, options_.executable_dir));
    return *duckdb_;
}

void LogService::use_catalog(const Json& catalog) {
    bus_.configure({static_cast<std::size_t>(setting(catalog, "log_store", "ring_lines_per_service", 2000)),
                    static_cast<std::size_t>(setting(catalog, "log_store", "ring_lines_global", 20000))});
    catalog_changed_ = true;
}

void LogService::start() {
    const auto log_to = [this](const char* name) {
        return [this, name](int level, const std::string& message, const Json& fields) { options_.log(name, level, message, fields); };
    };
    options_.database->with([this](db::Database& db) { seed_default_rules(db, options_.new_id); });
    if (options_.safe_mode) {
        options_.log("excubitor.boot", 40, "LOG SAFE MODE: file-tail / process-log-tail / error-detector / parquet compaction disabled", Json::object());
        return;
    }
    const auto publish = [this](const LogLine& line) { bus_.publish(line); };
    detector_ = std::make_unique<ErrorDetector>(ErrorDetectorDeps{options_.database, options_.new_id, options_.now_ms, log_to("excubitor.errors")});
    bus_.subscribe([this](const LogLine& line) { detector_->on_line(line); });
    day_files_ = std::make_unique<DayFileTail>(DayFileTailOptions{logs_root_, options_.root, publish, options_.now_ms, log_to("excubitor.file-tail")});
    process_logs_ = std::make_unique<ProcessLogTail>(
        ProcessLogTailOptions{options_.process_log_dir, publish, options_.now_ms, log_to("excubitor.process-log-tail")});

    monitor::PeriodicOptions tail_options;
    tail_options.run = [this] { tail(); };
    tail_options.interval = [] { return std::chrono::milliseconds(1000); };
    tail_options.on_error = [this](const std::string& error) { options_.log("excubitor.file-tail", 40, "log tail failed", Json{{"err", error}}); };
    tail_task_ = std::make_unique<monitor::PeriodicTask>(std::move(tail_options));
    tail_task_->start();

    monitor::PeriodicOptions maintenance;
    maintenance.run = [this] { maintain(); };
    maintenance.interval = [this] { return until_maintenance(); };
    maintenance.initial_delay = until_maintenance();
    maintenance.on_error = [this](const std::string& error) {
        options_.log("excubitor.parquet-compactor", 40, "parquet compaction tick failed", Json{{"err", error}});
    };
    maintenance_task_ = std::make_unique<monitor::PeriodicTask>(std::move(maintenance));
    maintenance_task_->start();
}

void LogService::stop() {
    if (tail_task_) tail_task_->stop();
    if (maintenance_task_) maintenance_task_->stop();
    tail_task_.reset();
    maintenance_task_.reset();
}

void LogService::tail() {
    if (catalog_changed_.exchange(false)) {
        try {
            const auto catalog = options_.catalog();
            day_files_->refresh(*catalog);
            process_logs_->refresh(*catalog);
        } catch (...) {
            catalog_changed_ = true;
            throw;
        }
    }
    day_files_->tick();
    process_logs_->tick();
}

std::chrono::milliseconds LogService::until_maintenance() const {
    const int hour = static_cast<int>(setting(*options_.catalog(), "log_store", "compact_hour_utc", 18));
    return std::chrono::milliseconds(ms_until_utc_hour(hour, options_.now_ms()));
}

void LogService::maintain() {
    const char* const name = "excubitor.parquet-compactor";
    const auto catalog = options_.catalog();
    const long long now = options_.now_ms();
    const auto summary = compact_previous_day(logs_root_, now, [this]() -> const DuckDbLibrary& { return duckdb(); },
                                              [&](const std::string& code, const std::string& error) {
                                                  options_.log(name, 40, "parquet compaction failed", Json{{"code", code}, {"err", error}});
                                              });
    const Json* retention = fields::member(*catalog, "retention");
    const bool sweep = retention == nullptr || fields::boolean(*retention, "enabled").value_or(true);
    const int deleted = sweep ? sweep_parquet_retention(logs_root_, setting(*catalog, "retention", "parquet_days", 90), now) : 0;
    if (summary.compacted > 0 || summary.failed > 0 || deleted > 0) {
        options_.log(name, 30, "parquet maintenance",
                     Json{{"date", summary.date}, {"compacted", summary.compacted}, {"skipped", summary.skipped}, {"failed", summary.failed},
                          {"parquet_deleted", deleted}});
    }
}

} // namespace excubitor::log
