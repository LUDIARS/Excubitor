// Domain: service-startup
#include "process/identity.hpp"

#include <algorithm>
#include <cstdlib>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <csignal>
#include <fstream>
#include <sstream>
#include <string>
#include <sys/types.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#endif

namespace excubitor::process {
namespace {

bool valid_pid(long long pid) { return pid > 0 && pid <= 0x7FFFFFFF; }

#ifdef _WIN32
class Handle {
public:
    explicit Handle(HANDLE handle) : handle_(handle) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    ~Handle() {
        if (handle_ != nullptr) CloseHandle(handle_);
    }
    [[nodiscard]] HANDLE get() const { return handle_; }

private:
    HANDLE handle_;
};

/** FILETIME (100 ns since 1601) to ms since 1970. */
EpochMs epoch_ms(const FILETIME& time) {
    ULARGE_INTEGER value;
    value.LowPart = time.dwLowDateTime;
    value.HighPart = time.dwHighDateTime;
    constexpr unsigned long long kEpochDifference = 116444736000000000ULL;
    return static_cast<EpochMs>((value.QuadPart - kEpochDifference) / 10000ULL);
}
#endif

} // namespace

bool is_pid_alive(long long pid) {
    if (!valid_pid(pid)) return false;
#ifdef _WIN32
    // libuv's uv_kill(pid, 0): an unopenable pid is ESRCH only for ERROR_INVALID_PARAMETER.
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid)));
    if (process.get() == nullptr) return GetLastError() != ERROR_INVALID_PARAMETER;
    return WaitForSingleObject(process.get(), 0) != WAIT_OBJECT_0;
#else
    if (kill(static_cast<pid_t>(pid), 0) == 0) return true;
    return errno != ESRCH;
#endif
}

StartProbe probe_start_time(long long pid) {
    if (!valid_pid(pid)) return {StartProbe::Kind::unreadable, 0};
#ifdef _WIN32
    Handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, static_cast<DWORD>(pid)));
    if (process.get() == nullptr) {
        // Not opened: gone only when Windows says the pid does not exist.
        return {GetLastError() == ERROR_INVALID_PARAMETER ? StartProbe::Kind::exited : StartProbe::Kind::unreadable, 0};
    }
    // A handle can outlive the process; Get-Process does not list such a pid either.
    if (WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0) return {StartProbe::Kind::exited, 0};
    FILETIME created{};
    FILETIME exited{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetProcessTimes(process.get(), &created, &exited, &kernel, &user)) return {StartProbe::Kind::unreadable, 0};
    return {StartProbe::Kind::started_at, epoch_ms(created)};
#elif defined(__APPLE__)
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID, static_cast<int>(pid)};
    struct kinfo_proc info {};
    std::size_t size = sizeof info;
    if (sysctl(mib, 4, &info, &size, nullptr, 0) != 0 || size == 0) {
        return {is_pid_alive(pid) ? StartProbe::Kind::unreadable : StartProbe::Kind::exited, 0};
    }
    const timeval start = info.kp_proc.p_starttime;
    return {StartProbe::Kind::started_at, static_cast<EpochMs>(start.tv_sec) * 1000 + start.tv_usec / 1000};
#else
    std::ifstream stat("/proc/" + std::to_string(pid) + "/stat");
    std::string line;
    if (!stat || !std::getline(stat, line)) {
        return {is_pid_alive(pid) ? StartProbe::Kind::unreadable : StartProbe::Kind::exited, 0};
    }
    // Field 22 (starttime, clock ticks after boot) follows the ")" that ends the command name.
    const std::size_t close = line.rfind(')');
    if (close == std::string::npos) return {StartProbe::Kind::unreadable, 0};
    std::istringstream fields(line.substr(close + 2));
    std::string field;
    unsigned long long ticks = 0;
    for (int index = 3; index <= 22 && (fields >> field); ++index) {
        if (index == 22) ticks = std::strtoull(field.c_str(), nullptr, 10);
    }
    std::ifstream boot("/proc/stat");
    unsigned long long boot_time = 0;
    for (std::string entry; std::getline(boot, entry);) {
        if (entry.rfind("btime ", 0) == 0) boot_time = std::strtoull(entry.c_str() + 6, nullptr, 10);
    }
    const long hertz = sysconf(_SC_CLK_TCK);
    if (ticks == 0 || boot_time == 0 || hertz <= 0) return {StartProbe::Kind::unreadable, 0};
    return {StartProbe::Kind::started_at,
            static_cast<EpochMs>(boot_time) * 1000 + static_cast<EpochMs>(ticks * 1000ULL / static_cast<unsigned long long>(hertz))};
#endif
}

IdentityCheck check_identity(long long pid, EpochMs expected_started_at, EpochMs tolerance_ms) {
    const StartProbe probe = probe_start_time(pid);
    if (probe.kind == StartProbe::Kind::exited) return {IdentityCheck::Result::exited, {}};
    if (probe.kind == StartProbe::Kind::unreadable) return {IdentityCheck::Result::unreadable, {}};
    if (std::llabs(probe.started_at - expected_started_at) > tolerance_ms) return {IdentityCheck::Result::recycled, {}};
    return {IdentityCheck::Result::ok, {pid, probe.started_at}};
}

std::optional<Identity> read_identity(long long pid) {
    const StartProbe probe = probe_start_time(pid);
    if (probe.kind != StartProbe::Kind::started_at) return std::nullopt;
    return Identity{pid, probe.started_at};
}

IdentityOutcome wait_for_identity(long long pid, EpochMs expected_started_at, const IdentityWaitOptions& options) {
    if (pid <= 0) return {IdentityOutcome::Result::unreadable, {}};
    const auto sleep = options.sleep ? options.sleep
                                     : std::function<void(std::chrono::milliseconds)>(
                                           [](std::chrono::milliseconds duration) { std::this_thread::sleep_for(duration); });
    const auto deadline = std::chrono::steady_clock::now() + std::max(std::chrono::milliseconds(0), options.timeout);
    while (true) {
        const StartProbe probe = options.probe(pid);
        if (probe.kind == StartProbe::Kind::started_at &&
            std::llabs(probe.started_at - expected_started_at) <= options.tolerance_ms) {
            return {IdentityOutcome::Result::ok, {pid, probe.started_at}};
        }
        const auto reason = probe.kind == StartProbe::Kind::exited ? IdentityOutcome::Result::exited
                                                                   : IdentityOutcome::Result::unreadable;
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
        if (remaining.count() <= 0) return {reason, {}};
        sleep(std::min(std::max(std::chrono::milliseconds(1), options.retry_interval), remaining));
    }
}

} // namespace excubitor::process
