// Domain: scanner
// Every process of this machine in one read (src/memory/process-sampler.ts listProcesses): pid, parent,
// resident memory, cumulative CPU time, name, start time and command line. Windows asks the kernel
// (NtQuerySystemInformation and NtQueryInformationProcess) instead of starting PowerShell; elsewhere it
// is the same `ps` as Node, parsed the same way.
#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::monitor {

struct ProcEntry {
    long long pid = 0;
    long long ppid = 0;
    /** Working set (Windows) or RSS in bytes. */
    double rss = 0;
    std::optional<std::string> name;
    /** Milliseconds since the Unix epoch. */
    std::optional<double> started_at;
    std::optional<std::string> command_line;
    /** Cumulative CPU time since the process started, in ms. */
    std::optional<double> cpu_ms;
};

/** listProcesses(): nullopt when the listing failed. */
std::optional<std::vector<ProcEntry>> list_processes();

/** parsePosixCpuTime: "[[DD-]HH:]MM:SS" in ms. */
std::optional<double> parse_posix_cpu_time(std::string_view raw);
/** parsePosixProcList: `ps -eo pid=,ppid=,rss=,time=,etimes=,comm=,args=`. */
std::vector<ProcEntry> parse_posix_proc_list(std::string_view raw, double sampled_at);

struct TreeUsage {
    double rss_bytes = 0;
    int process_count = 0;
    /** nullopt when no process of the tree has a CPU time. */
    std::optional<double> cpu_ms;
};
/** sumTreeRss and sumTreeCpu: root_pid and all its descendants; zero processes when it is gone. */
TreeUsage sum_tree(const std::vector<ProcEntry>& processes, long long root_pid);

} // namespace excubitor::monitor
