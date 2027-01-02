// Domain: service-startup
#include "process/process_log.hpp"

#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <system_error>

namespace excubitor::process {
namespace {

constexpr double kDefaultMaxLogMb = 32;
constexpr std::size_t kMaxDetailChars = 2000;

std::string trim(const std::string& text) {
    const char* space = " \t\r\n\f\v";
    const std::size_t begin = text.find_first_not_of(space);
    if (begin == std::string::npos) return {};
    return text.substr(begin, text.find_last_not_of(space) - begin + 1);
}

std::string quote(const std::string& value) { return lapilli::json::stringify(lapilli::Json(value)); }

std::string first_line(const std::string& text) {
    const std::size_t newline = text.find('\n');
    std::string line = text.substr(0, newline);
    if (newline != std::string::npos && !line.empty() && line.back() == '\r') line.pop_back();
    return line;
}

std::string rest_lines(const std::string& text) {
    const std::size_t newline = text.find('\n');
    return newline == std::string::npos ? std::string() : text.substr(newline + 1);
}

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    std::size_t start = 0;
    while (true) {
        const std::size_t end = text.find('\n', start);
        std::string line = text.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(std::move(line));
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return lines;
}

/** indentDetail: the last 2000 UTF-16 units (prefixed with an ellipsis when cut), indented. */
std::vector<std::string> indent_detail(const std::string& detail) {
    std::string trimmed = trim(detail);
    if (trimmed.empty()) return {};
    const std::u16string units = lapilli::text::to_utf16(trimmed);
    if (units.size() > kMaxDetailChars) {
        trimmed = "\xE2\x80\xA6" + lapilli::text::to_utf8(std::u16string_view(units).substr(units.size() - kMaxDetailChars));
    }
    std::vector<std::string> out;
    for (const std::string& line : split_lines(trimmed)) out.push_back("[excubitor]   " + line);
    return out;
}

/** Number(raw) for the decimal forms an operator writes; NaN otherwise. */
double js_number(const std::string& raw) {
    const std::string text = trim(raw);
    if (text.empty()) return 0;
    char* end = nullptr;
    const double value = std::strtod(text.c_str(), &end);
    return end == text.c_str() + text.size() ? value : std::nan("");
}

void rotate_if_oversized(const ProcessLogConfig& config, const std::string& file, std::uint64_t limit) {
    const std::string dir = process_log_dir(config);
    // Only a file directly in the log dir: a code with "../" or a sub-directory is not rotated.
    if (node_path::dirname(file) != dir) {
        config.warn("skipping rotation for path outside the process log dir: " + file);
        return;
    }
    std::error_code error;
    const auto path = lapilli::fs::from_utf8(file);
    const auto size = std::filesystem::file_size(path, error);
    if (error || size <= limit) return;
    const auto archive = lapilli::fs::from_utf8(file + ".1");
    std::filesystem::remove(archive, error);
    std::filesystem::rename(path, archive, error);
    if (error) config.warn("process log rotation failed for " + file + " (append continues): " + error.message());
}

} // namespace

std::string process_log_dir(const ProcessLogConfig& config) {
    if (config.dir_env && !config.dir_env->empty()) return node_path::resolve(config.cwd, *config.dir_env);
    return node_path::resolve(config.cwd, node_path::join(node_path::join(config.cwd, "data"), "process-logs"));
}

std::string process_log_file(const ProcessLogConfig& config, const std::string& code, const std::string& channel) {
    return node_path::join(process_log_dir(config), code + (channel == "stderr" ? ".err.log" : ".out.log"));
}

std::uint64_t max_log_bytes(const ProcessLogConfig& config) {
    const double raw = config.max_mb_env ? js_number(*config.max_mb_env) : std::nan("");
    const double mb = std::isfinite(raw) && raw > 0 ? raw : kDefaultMaxLogMb;
    return static_cast<std::uint64_t>(std::floor(mb * 1024 * 1024));
}

ProcessLogPaths ensure_process_log_paths(const ProcessLogConfig& config, const std::string& code) {
    std::filesystem::create_directories(lapilli::fs::from_utf8(process_log_dir(config)));
    ProcessLogPaths paths{process_log_file(config, code, "stdout"), process_log_file(config, code, "stderr")};
    const std::uint64_t limit = max_log_bytes(config);
    rotate_if_oversized(config, paths.stdout_path, limit);
    rotate_if_oversized(config, paths.stderr_path, limit);
    return paths;
}

FormattedLifecycle format_lifecycle_event(const LifecycleEvent& event, const std::string& now_iso) {
    const std::string head = "[excubitor] " + now_iso;
    switch (event.kind) {
    case LifecycleEvent::Kind::build_start:
        return {"stdout", {head + " build start reason=" + event.reason + " command=" + quote(event.command) +
                           " cwd=" + quote(event.cwd.value_or(""))}};
    case LifecycleEvent::Kind::build_failed: {
        FormattedLifecycle out{"stderr",
                               {head + " " + kStartFailureMarker + " build failed reason=" + event.reason + " exit=" +
                                (event.exit_code ? std::to_string(*event.exit_code) : "null") +
                                " command=" + quote(event.command)}};
        for (std::string& line : indent_detail(event.output)) out.lines.push_back(std::move(line));
        return out;
    }
    case LifecycleEvent::Kind::start:
        return {"stdout",
                {head + " ===== start strategy=" + event.strategy + " restart=" + std::to_string(event.restart_count) +
                     " version=" + event.version,
                 head + " command=" + quote(event.command) + " cwd=" + quote(event.cwd.value_or("(default)"))}};
    case LifecycleEvent::Kind::spawned:
        return {"stdout", {head + " spawned pid=" + (event.pid ? std::to_string(*event.pid) : "?") +
                           " strategy=" + event.strategy}};
    case LifecycleEvent::Kind::start_failed: {
        FormattedLifecycle out{
            "stderr",
            {head + " " + kStartFailureMarker + " start failed" +
             (event.retained_pid ? " (pid " + std::to_string(*event.retained_pid) + " may still be running)" : "") +
             ": " + first_line(event.message)}};
        for (std::string& line : indent_detail(rest_lines(event.message))) out.lines.push_back(std::move(line));
        return out;
    }
    }
    return {};
}

void append_lifecycle_event(const ProcessLogConfig& config, const std::string& code, const LifecycleEvent& event) {
    const FormattedLifecycle formatted = format_lifecycle_event(event, iso_now());
    std::string text;
    for (const std::string& line : formatted.lines) text += line + "\n";
    const std::string file = process_log_file(config, code, formatted.channel);
    std::ofstream stream(lapilli::fs::from_utf8(file), std::ios::binary | std::ios::app);
    if (stream) stream.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!stream) config.warn("failed to append lifecycle log for " + code + " (" + file + ")");
}

std::string iso_time(long long ms) {
    using namespace std::chrono;
    const sys_time<milliseconds> at{milliseconds(ms)};
    const auto day = floor<days>(at);
    const year_month_day date(day);
    const hh_mm_ss time(at - day);
    char buffer[64];
    std::snprintf(buffer, sizeof buffer, "%04d-%02u-%02uT%02d:%02d:%02d.%03dZ", static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
                  static_cast<unsigned>(date.day()), static_cast<int>(time.hours().count()), static_cast<int>(time.minutes().count()),
                  static_cast<int>(time.seconds().count()), static_cast<int>(time.subseconds().count()));
    return buffer;
}

std::string iso_now() {
    return iso_time(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
}

} // namespace excubitor::process
