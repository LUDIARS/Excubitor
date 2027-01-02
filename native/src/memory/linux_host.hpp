// Domain: resource-monitoring
#pragma once
#include "memory/observation.hpp"
#include <chrono>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>

namespace excubitor::memory {
// Linux host aggregates only. Match the counters used by os.cpus().times:
// user, nice, system, idle and irq. Never add guest time a second time.
inline std::optional<CpuTicks> aggregate_ticks(std::istream& input) {
    std::string line, label;
    std::getline(input,line);
    std::istringstream fields(line);
    std::uint64_t user,nice,system,idle,wait,irq;
    if (!(fields>>label>>user>>nice>>system>>idle>>wait>>irq) || label!="cpu") return {};
    std::uint64_t total=0;
    for (auto n : {user,nice,system,idle,irq}) {
        if (n>std::numeric_limits<std::uint64_t>::max()-total) return {};
        total+=n;
    }
    return CpuTicks{idle,total};
}

struct LinuxHost {
    std::optional<Bytes> total, available;
    std::optional<unsigned> cores;
    std::optional<CpuTicks> before, after;
};

inline LinuxHost linux_memory(std::istream& input) {
    LinuxHost result;
    std::string line;
    while (std::getline(input,line)) {
        std::istringstream fields(line);
        std::string key,unit;
        Bytes kb;
        if (!(fields>>key>>kb>>unit) || unit!="kB" || kb>std::numeric_limits<Bytes>::max()/1024) continue;
        if (key=="MemTotal:") result.total=kb*1024;
        if (key=="MemAvailable:") result.available=kb*1024;
        if (result.total && result.available) break;
    }
    return result;
}

inline LinuxHost sample_linux_host(Millis delay) {
    std::ifstream mem("/proc/meminfo");
    auto result=linux_memory(mem);
    const auto cores=::sysconf(_SC_NPROCESSORS_ONLN);
    if (cores>0 && static_cast<unsigned long>(cores)<=std::numeric_limits<unsigned>::max())
        result.cores=static_cast<unsigned>(cores);
    auto ticks=[] { std::ifstream stat("/proc/stat"); return aggregate_ticks(stat); };
    result.before=ticks();
    std::this_thread::sleep_for(std::chrono::milliseconds(delay));
    result.after=ticks();
    return result;
}
} // namespace excubitor::memory
