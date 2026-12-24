// Domain: logging
// The log side of excubitor-backend.exe: the lines the services write come in through the two tails, go to
// the ring buffers, the listeners (SSE) and the error rules; once a day the ended day is packed.
// With --no-logs (log safe mode) start() starts nothing: the routes still answer, from empty buffers.
#pragma once

#include "common/env.hpp"
#include "db/shared_database.hpp"
#include "log/day_file_tail.hpp"
#include "log/duckdb.hpp"
#include "log/error_detector.hpp"
#include "log/log_bus.hpp"
#include "log/process_log_tail.hpp"
#include "monitor/periodic.hpp"

#include <lapilli/json.hpp>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace excubitor::log {

struct LogServiceOptions {
    const env::Reader* env = nullptr;
    /** The Excubitor checkout. */
    std::string root;
    std::string executable_dir;
    std::string process_log_dir;
    db::SharedDatabase* database = nullptr;
    std::function<std::shared_ptr<const lapilli::Json>()> catalog;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    /** logger name, pino level, message, fields */
    std::function<void(const std::string& logger, int level, const std::string& message, const lapilli::Json& fields)> log;
    bool safe_mode = false;
};

/** Thread-safety: thread-safe (bus(), duckdb(), use_catalog()), except start() and stop(), which are the owner's. Reentrancy: never stop() from LogServiceOptions, it waits for that thread. */
class LogService {
public:
    explicit LogService(LogServiceOptions options);
    ~LogService();
    LogService(const LogService&) = delete;
    LogService& operator=(const LogService&) = delete;

    void start();
    void stop();
    /** The catalog changed: the ring sizes now, the services to follow with the next tick. */
    void use_catalog(const lapilli::Json& catalog);

    [[nodiscard]] LogBus& bus() { return bus_; }
    [[nodiscard]] const std::string& logs_root() const { return logs_root_; }
    /** Loaded on first use. Throws DuckDbError; the next call tries again. */
    const DuckDbLibrary& duckdb();

private:
    void tail();
    void maintain();
    [[nodiscard]] std::chrono::milliseconds until_maintenance() const;

    LogServiceOptions options_;
    std::string logs_root_;
    LogBus bus_;
    std::unique_ptr<ErrorDetector> detector_;
    std::unique_ptr<DayFileTail> day_files_;
    std::unique_ptr<ProcessLogTail> process_logs_;
    std::atomic<bool> catalog_changed_{true};
    std::mutex duckdb_mutex_;
    std::unique_ptr<DuckDbLibrary> duckdb_;
    std::unique_ptr<monitor::PeriodicTask> tail_task_;
    std::unique_ptr<monitor::PeriodicTask> maintenance_task_;
};

} // namespace excubitor::log
