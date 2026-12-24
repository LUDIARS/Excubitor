// Domain: resource-monitoring
// This machine's memory, CPU and disks (os.totalmem / freemem / cpus and fs.statfs of
// src/memory/host-sampler.ts and resource-sampler.ts).
#pragma once

#include "memory/rules.hpp"

#include <optional>
#include <string>
#include <vector>

namespace excubitor::memory {

struct MachineMemory {
    double total_bytes = 0;
    /** What a program could still get: MemAvailable, ullAvailPhys, or free + inactive + speculative pages. */
    double free_bytes = 0;
};
/** Zeroes when the system does not say. */
MachineMemory machine_memory();

int cpu_count();

/** All CPUs since the machine started, in any unit. */
struct CpuTimes {
    double idle = 0;
    double total = 0;
};
std::optional<CpuTimes> cpu_times();
/** The busy share in between, one decimal; nullopt when no time went by. */
std::optional<double> cpu_busy_pct(const CpuTimes& before, const CpuTimes& now);

/** The disks that can be read, each path once. */
std::vector<DiskUsage> disk_usage(const std::vector<std::string>& paths);

} // namespace excubitor::memory
