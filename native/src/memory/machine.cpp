// Domain: resource-monitoring
#include "memory/machine.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif

namespace excubitor::memory {

#ifdef _WIN32

MachineMemory machine_memory() {
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof status;
    if (!GlobalMemoryStatusEx(&status)) return {};
    return {static_cast<double>(status.ullTotalPhys), static_cast<double>(status.ullAvailPhys)};
}

int cpu_count() { return static_cast<int>(GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)); }

std::optional<CpuTimes> cpu_times() {
    FILETIME idle{};
    FILETIME kernel{};
    FILETIME user{};
    if (!GetSystemTimes(&idle, &kernel, &user)) return std::nullopt;
    const auto ticks = [](const FILETIME& time) { return static_cast<double>((static_cast<unsigned long long>(time.dwHighDateTime) << 32) | time.dwLowDateTime); };
    // The kernel time holds the idle time.
    return CpuTimes{ticks(idle), ticks(kernel) + ticks(user)};
}

#elif defined(__APPLE__)

MachineMemory machine_memory() {
    std::uint64_t total = 0;
    std::size_t size = sizeof total;
    vm_size_t page = 0;
    vm_statistics64_data_t stats{};
    mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
    if (sysctlbyname("hw.memsize", &total, &size, nullptr, 0) != 0 || host_page_size(mach_host_self(), &page) != KERN_SUCCESS ||
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the Mach API takes host_info_t (§C2.5)
        host_statistics64(mach_host_self(), HOST_VM_INFO64, reinterpret_cast<host_info64_t>(&stats), &count) != KERN_SUCCESS) {
        return {};
    }
    // free_count holds the speculative pages already.
    return {static_cast<double>(total), (static_cast<double>(stats.free_count) + stats.inactive_count) * static_cast<double>(page)};
}

int cpu_count() { return static_cast<int>(std::max(1u, std::thread::hardware_concurrency())); }

std::optional<CpuTimes> cpu_times() {
    host_cpu_load_info_data_t load{};
    mach_msg_type_number_t count = HOST_CPU_LOAD_INFO_COUNT;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the Mach API takes host_info_t (§C2.5)
    if (host_statistics(mach_host_self(), HOST_CPU_LOAD_INFO, reinterpret_cast<host_info_t>(&load), &count) != KERN_SUCCESS) return std::nullopt;
    CpuTimes times;
    for (const natural_t ticks : load.cpu_ticks) times.total += ticks;
    times.idle = load.cpu_ticks[CPU_STATE_IDLE];
    return times;
}

#else

MachineMemory machine_memory() {
    std::ifstream file("/proc/meminfo");
    MachineMemory memory;
    std::string line;
    while (std::getline(file, line)) {
        std::istringstream words(line);
        std::string name;
        double kilobytes = 0;
        if (!(words >> name >> kilobytes)) continue;
        if (name == "MemTotal:") memory.total_bytes = kilobytes * 1024;
        if (name == "MemAvailable:") memory.free_bytes = kilobytes * 1024;
    }
    return memory;
}

int cpu_count() {
    std::ifstream file("/proc/stat");
    std::string line;
    int count = 0;
    while (std::getline(file, line)) count += line.size() > 3 && line.rfind("cpu", 0) == 0 && line[3] >= '0' && line[3] <= '9' ? 1 : 0;
    return std::max(count, 1);
}

std::optional<CpuTimes> cpu_times() {
    std::ifstream file("/proc/stat");
    std::string name;
    if (!(file >> name) || name != "cpu") return std::nullopt;
    // user nice system idle iowait irq: what os.cpus() adds up, all but iowait.
    double value[6] = {};
    for (double& field : value) {
        if (!(file >> field)) return std::nullopt;
    }
    return CpuTimes{value[3], value[0] + value[1] + value[2] + value[3] + value[5]};
}

#endif

std::optional<double> cpu_busy_pct(const CpuTimes& before, const CpuTimes& now) {
    const double total = now.total - before.total;
    if (total <= 0) return std::nullopt;
    return lapilli::js_math::js_round((1 - (now.idle - before.idle) / total) * 1000) / 10;
}

std::vector<DiskUsage> disk_usage(const std::vector<std::string>& paths) {
    std::vector<DiskUsage> out;
    for (const auto& path : paths) {
        if (lapilli::text::js_trim(path).empty() || std::any_of(out.begin(), out.end(), [&path](const DiskUsage& disk) { return disk.path == path; })) continue;
        std::error_code ec;
        const auto space = std::filesystem::space(lapilli::fs::from_utf8(path), ec);
        if (!ec) out.push_back({path, static_cast<double>(space.available), static_cast<double>(space.capacity)});
    }
    return out;
}

} // namespace excubitor::memory
