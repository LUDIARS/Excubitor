// Domain: local-control
#include "supervisor/supervisor_log.hpp"

#include "common/node_path.hpp"

#include <lapilli/fs.hpp>

#include <chrono>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#include <io.h>
#include <share.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace excubitor::supervisor {
namespace {

SupervisorLog* g_fatal_log = nullptr;
constexpr const char* kSupervisorLogger = "excubitor.supervisor";

long long epoch_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

[[noreturn]] void on_terminate() {
    std::string message = "std::terminate";
    if (const auto current = std::current_exception()) {
        try {
            std::rethrow_exception(current);
        } catch (const std::exception& error) {
            message = error.what();
        } catch (...) {
            message = "unknown exception";
        }
    }
    if (g_fatal_log != nullptr) {
        Json fields = Json::object();
        fields["err"] = message;
        g_fatal_log->fatal(kSupervisorLogger, "supervisor uncaught exception; exiting for OS restart", fields);
    }
    std::_Exit(1);
}

#ifdef _WIN32
LONG WINAPI on_unhandled(EXCEPTION_POINTERS* info) {
    if (g_fatal_log != nullptr) {
        char code[32];
        std::snprintf(code, sizeof(code), "0x%08lX",
                      info != nullptr && info->ExceptionRecord != nullptr ? static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode) : 0UL);
        Json fields = Json::object();
        fields["err"] = std::string("unhandled exception ") + code;
        g_fatal_log->fatal(kSupervisorLogger, "supervisor uncaught exception; exiting for OS restart", fields);
    }
    ExitProcess(1);
}
#endif

} // namespace

std::string supervisor_log_path(const std::string& root_dir) {
    return node_path::join(node_path::join(node_path::join(root_dir, "data"), "process-logs"), "excubitor-supervisor.log");
}

int log_level_value(const std::string& name) {
    if (name == "trace") return 10;
    if (name == "debug") return 20;
    if (name == "info") return 30;
    if (name == "warn") return 40;
    if (name == "error") return 50;
    if (name == "fatal") return 60;
    if (name == "silent") return 1000;
    return 0;
}

std::string format_log_line(int level, long long time_ms, const std::string& name, long long pid, const Json& fields,
                            const std::string& message) {
    Json line = Json::object();
    line["level"] = level;
    line["time"] = time_ms;
    line["name"] = name;
    line["pid"] = pid;
    if (fields.is_object()) {
        for (const auto& item : fields.items()) line[item.key()] = item.value();
    }
    line["msg"] = message;
    return lapilli::json::stringify(line);
}

SupervisorLog::SupervisorLog(const std::string& path, SupervisorLogOptions options) : options_(std::move(options)) {
    const int threshold = log_level_value(options_.level);
    threshold_ = threshold == 0 ? 30 : threshold;
    if (!options_.now_ms) options_.now_ms = epoch_ms;
    const auto native = lapilli::fs::from_utf8(path);
    std::error_code ec;
    std::filesystem::create_directories(native.parent_path(), ec);
#ifdef _WIN32
    // Others may read, rename or delete the file while it is open (like Node's fs streams).
    file_ = _wfsopen(native.c_str(), L"ab", _SH_DENYNO);
#else
    file_ = std::fopen(native.c_str(), "ab");
#endif
    if (file_ == nullptr) throw std::runtime_error("cannot open the supervisor log " + path);
}

SupervisorLog::~SupervisorLog() {
    if (g_fatal_log == this) g_fatal_log = nullptr;
    if (file_ != nullptr) std::fclose(file_);
}

void SupervisorLog::write(int level, const std::string& name, const Json& fields, const std::string& message) {
    if (level < threshold_) return;
    const std::string line = format_log_line(level, options_.now_ms(), name, options_.pid, fields, message) + "\n";
    std::lock_guard<std::mutex> lock(mutex_);
    std::fwrite(line.data(), 1, line.size(), file_);
    std::fflush(file_);
#ifdef _WIN32
    // The fatal line must survive the process exit right after it.
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the CRT returns a HANDLE as an integer (§C2.5)
    if (level >= 60) FlushFileBuffers(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(file_))));
#else
    if (level >= 60) fsync(fileno(file_));
#endif
    if (options_.to_stdout) {
        std::fwrite(line.data(), 1, line.size(), stdout);
        std::fflush(stdout);
    }
}

void install_supervisor_fatal_handlers(SupervisorLog& log) {
    g_fatal_log = &log;
    std::set_terminate(on_terminate);
#ifdef _WIN32
    SetUnhandledExceptionFilter(on_unhandled);
#endif
}

} // namespace excubitor::supervisor
