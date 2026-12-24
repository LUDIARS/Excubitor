// Domain: local-control
// The supervisor's own log (src/local-control/supervisor-log.ts). Started by the Scheduled Task,
// its stdout goes nowhere, so every line also goes to data/process-logs/excubitor-supervisor.log,
// written and flushed before the call returns (a fatal line must be on disk before the exit).
// The lines are pino's: {"level":30,"time":<ms>,"name":...,"pid":...,<fields>,"msg":...}.
// An unexpected exception (std::terminate, an unhandled SEH exception on Windows) writes a fatal
// line and exits 1, for the Task to restart the supervisor.
#pragma once
#include <lapilli/json.hpp>
#include <cstdio>
#include <functional>
#include <mutex>
#include <string>

namespace excubitor::supervisor {

using lapilli::Json;

/** <root>/data/process-logs/excubitor-supervisor.log */
std::string supervisor_log_path(const std::string& root_dir);

/** pino's numeric level for a name (trace 10 .. fatal 60); nullopt-like 0 for an unknown name. */
int log_level_value(const std::string& name);

/** One pino line (without the newline). */
std::string format_log_line(int level, long long time_ms, const std::string& name, long long pid, const Json& fields,
                            const std::string& message);

struct SupervisorLogOptions {
    /** EXCUBITOR_LOG_LEVEL (an unknown name means info). */
    std::string level = "info";
    bool to_stdout = true;
    std::function<long long()> now_ms;
    long long pid = 0;
};

/** Thread-safety: thread-safe (one line at a time). Reentrancy: calls only now_ms, without the lock held. */
class SupervisorLog {
public:
    /** Creates the folder and opens the file for appending. Throws std::runtime_error. */
    SupervisorLog(const std::string& path, SupervisorLogOptions options);
    ~SupervisorLog();
    SupervisorLog(const SupervisorLog&) = delete;
    SupervisorLog& operator=(const SupervisorLog&) = delete;

    void write(int level, const std::string& name, const Json& fields, const std::string& message);
    void info(const std::string& name, const std::string& message, const Json& fields = Json::object()) { write(30, name, fields, message); }
    void warn(const std::string& name, const std::string& message, const Json& fields = Json::object()) { write(40, name, fields, message); }
    void error(const std::string& name, const std::string& message, const Json& fields = Json::object()) { write(50, name, fields, message); }
    void fatal(const std::string& name, const std::string& message, const Json& fields = Json::object()) { write(60, name, fields, message); }

private:
    std::FILE* file_ = nullptr;
    SupervisorLogOptions options_;
    int threshold_ = 30;
    std::mutex mutex_;
};

/**
 * installSupervisorFatalHandlers: std::terminate (an exception nothing caught, on any thread) and,
 * on Windows, an unhandled SEH exception write a fatal line and end the process with exit code 1.
 * The log must outlive the process.
 */
void install_supervisor_fatal_handlers(SupervisorLog& log);

} // namespace excubitor::supervisor
