// Domain: local-control
// excubitor-supervisor: the native local-control supervisor (src/service-runner.ts).
//
//   excubitor-supervisor [--service-name=<name>] [--port=<1..65535>]
//       runs the supervisor in the current directory (the Excubitor checkout), as the Scheduled
//       Task does. Bad arguments: "[service-runner] <reason>" on stderr and exit code 2.
//   excubitor-supervisor breakaway-launch
//       the short-lived launcher WMI starts outside the supervisor's job (process/breakaway.hpp).
//
// Ctrl+C / Ctrl+Break / console close (SIGINT / SIGTERM elsewhere) close the supervisor: the
// accepted operations drain, the services and the Excubitor backend keep running.
#include "common/env.hpp"
#include "process/breakaway.hpp"
#include "secrets/master_key.hpp"
#include "supervisor/local_control_supervisor.hpp"
#include "supervisor/service_runner_args.hpp"
#include "supervisor/supervisor_log.hpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <windows.h>
#else
#include <csignal>
#include <cstdlib>
#include <unistd.h>
#endif

namespace {

std::atomic<int> g_stop_signal{0};

#ifdef _WIN32
BOOL WINAPI on_console_event(DWORD event) {
    switch (event) {
        case CTRL_C_EVENT:
            g_stop_signal = 2;
            return TRUE;
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            g_stop_signal = 15;
            return TRUE;
        default:
            return FALSE;
    }
}

void set_environment(const std::string& name, const std::string& value) {
    SetEnvironmentVariableW(excubitor::env::widen(name).c_str(), excubitor::env::widen(value).c_str());
}

long long current_pid() { return static_cast<long long>(GetCurrentProcessId()); }
#else
void on_signal(int signal) { g_stop_signal = signal; }

void set_environment(const std::string& name, const std::string& value) { setenv(name.c_str(), value.c_str(), 1); }

long long current_pid() { return static_cast<long long>(getpid()); }
#endif

void write_stderr(const std::string& text) { std::fwrite(text.data(), 1, text.size(), stderr); }

std::string current_directory() {
    std::error_code ec;
    const auto path = std::filesystem::current_path(ec);
#ifdef _WIN32
    return excubitor::env::narrow(path.wstring());
#else
    return path.string();
#endif
}

int run_supervisor(const std::vector<std::string>& args) {
    namespace sv = excubitor::supervisor;
    try {
        for (const auto& [name, value] : sv::service_runner_environment(args, excubitor::env::get("EXCUBITOR_SERVICE_NAME"))) {
            set_environment(name, value);
        }
    } catch (const std::exception& error) {
        write_stderr(std::string("[service-runner] ") + error.what() + "\n");
        return 2;
    }

    const std::string root = current_directory();
    const long long pid = current_pid();
    sv::SupervisorLogOptions log_options;
    log_options.level = excubitor::env::get("EXCUBITOR_LOG_LEVEL").value_or("info");
    log_options.pid = pid;
    sv::SupervisorLog log(sv::supervisor_log_path(root), log_options);
    sv::install_supervisor_fatal_handlers(log);
    constexpr const char* kLogger = "excubitor.supervisor";

#ifdef _WIN32
    SetConsoleCtrlHandler(on_console_event, TRUE);
#else
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
#endif

    try {
        // The first service that starts already needs its secret-agent token, which is derived from this key.
        excubitor::secrets::ensure_master_key(excubitor::env::process_reader());
    } catch (const std::exception& error) {
        lapilli::Json fields = lapilli::Json::object();
        fields["err"] = error.what();
        log.error(kLogger, "the master key cannot be used", fields);
    }

    sv::LocalControlSupervisorOptions options;
    options.root_dir = root;
    options.pid = pid;
    options.log = &log;
    sv::LocalControlSupervisor supervisor(options);
    try {
        supervisor.start();
        log.info(kLogger, "local-control supervisor listening");
    } catch (const std::exception& error) {
        lapilli::Json fields = lapilli::Json::object();
        fields["err"] = error.what();
        log.error(kLogger, "supervisor start failed", fields);
        return 1;
    }

    while (g_stop_signal.load() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(200));
    lapilli::Json fields = lapilli::Json::object();
    fields["signal"] = g_stop_signal.load() == 2 ? "SIGINT" : "SIGTERM";
    log.info(kLogger, "stopping local-control supervisor", fields);
    try {
        supervisor.close();
    } catch (const std::exception& error) {
        lapilli::Json failure = lapilli::Json::object();
        failure["err"] = error.what();
        log.error(kLogger, "supervisor shutdown failed", failure);
        return 1;
    }
    return 0;
}

int run(const std::vector<std::string>& args) {
#ifdef _WIN32
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stderr), _O_BINARY);
#endif
    if (args.size() == 1 && args[0] == excubitor::process::kBreakawayLaunchCommand) {
        return excubitor::process::run_breakaway_launcher();
    }
    return run_supervisor(args);
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(excubitor::env::narrow(argv[i]));
    return run(args);
}
#else
int main(int argc, char** argv) { return run(std::vector<std::string>(argv + 1, argv + argc)); }
#endif
