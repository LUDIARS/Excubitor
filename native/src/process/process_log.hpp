// Domain: service-startup
// The service process logs (log/process-file.ts) and the start records written into them
// (log/lifecycle-log.ts):
//   - <dir>/<code>.out.log and <code>.err.log, dir = EXCUBITOR_PROCESS_LOG_DIR or data/process-logs
//   - rotated only when a service starts (a running child holds the file): over the limit
//     (EXCUBITOR_PROCESS_LOG_MAX_MB, 32 by default) the file becomes <file>.1
//   - start records begin with "[excubitor]"; failures go to the err log with
//     "[excubitor-start-failure]", which the default error rule turns into an error task
#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::process {

inline constexpr char kStartFailureMarker[] = "[excubitor-start-failure]";

struct ProcessLogConfig {
    /** EXCUBITOR_PROCESS_LOG_DIR (nullopt / empty: <cwd>/data/process-logs). */
    std::optional<std::string> dir_env;
    /** EXCUBITOR_PROCESS_LOG_MAX_MB. */
    std::optional<std::string> max_mb_env;
    std::string cwd;
    std::function<void(const std::string&)> warn = [](const std::string&) {};
};

std::string process_log_dir(const ProcessLogConfig& config);
/** processLogFile(code, channel): channel "stderr" -> .err.log, anything else -> .out.log. */
std::string process_log_file(const ProcessLogConfig& config, const std::string& code, const std::string& channel);
/** maxLogBytes. */
std::uint64_t max_log_bytes(const ProcessLogConfig& config);

struct ProcessLogPaths {
    std::string stdout_path;
    std::string stderr_path;
};

/** ensureProcessLogPaths: the directory exists and both files are rotated when oversized. */
ProcessLogPaths ensure_process_log_paths(const ProcessLogConfig& config, const std::string& code);

/** LifecycleEvent. */
struct LifecycleEvent {
    enum class Kind { build_start, build_failed, start, spawned, start_failed };
    Kind kind = Kind::start;
    std::string reason;
    std::string command;
    std::optional<std::string> cwd;
    std::optional<long long> exit_code;
    std::string output;
    std::string version;
    long long restart_count = 0;
    std::string strategy;
    std::optional<long long> pid;
    std::string message;
    std::optional<long long> retained_pid;
};

struct FormattedLifecycle {
    /** "stdout" or "stderr". */
    std::string channel;
    std::vector<std::string> lines;
};

/** formatLifecycleEvent at `now_iso` (Date#toISOString()). */
FormattedLifecycle format_lifecycle_event(const LifecycleEvent& event, const std::string& now_iso);

/** appendLifecycleEvent: best effort, a failure is only warned. */
void append_lifecycle_event(const ProcessLogConfig& config, const std::string& code, const LifecycleEvent& event);

/** new Date().toISOString(). */
std::string iso_now();
/** new Date(ms).toISOString() */
std::string iso_time(long long ms);

} // namespace excubitor::process
