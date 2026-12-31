// Domain: resource-monitoring
// The memory WSL uses (src/memory/wsl-sampler.ts), on Windows only: inside each distribution through
// wsl.exe, and the virtual machine's own process (vmmem) from the process list.
// A wsl.exe that does not answer leaves handles and orphans behind, so after three failures in a row the
// distributions are left alone for ten minutes; then one try decides.
#pragma once

#include "monitor/process_table.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::memory {

struct WslSample {
    /** The distribution, or "vmmem". */
    std::string key;
    double rss_bytes = 0;
    std::optional<double> cpu_pct;
    lapilli::Json detail;
};

/** parseDistroList: without the ones Docker Desktop and Rancher Desktop keep for themselves. */
std::vector<std::string> parse_distro_list(const std::string& raw);
/** parseMeminfo: {total, available} in bytes. */
std::optional<std::pair<double, double>> parse_meminfo(const std::string& raw);
/** parseProcStat: {busy, total} of the `cpu` line. */
std::optional<std::pair<double, double>> parse_proc_stat(const std::string& raw);

struct WslDeps {
    /** wsl.exe with these arguments: its output, nullopt when it failed or did not answer in 8 s. */
    std::function<std::optional<std::string>(const std::vector<std::string>& args)> run;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

/** The real wsl.exe. */
std::optional<std::string> run_wsl(const std::vector<std::string>& args);

/** Not thread-safe. */
class WslSampler {
public:
    explicit WslSampler(WslDeps deps) : deps_(std::move(deps)) {}

    /** `distros` empty: the ones wsl.exe lists, read again every five minutes. */
    std::vector<WslSample> sample(const std::vector<std::string>& distros, const std::vector<monitor::ProcEntry>* processes);

private:
    [[nodiscard]] bool allowed() const { return !open_until_ || deps_.now_ms() >= *open_until_; }
    std::optional<std::string> probe(const std::vector<std::string>& args);
    std::vector<std::string> targets(const std::vector<std::string>& distros);

    WslDeps deps_;
    int failures_ = 0;
    std::optional<long long> open_until_;
    std::vector<std::string> listed_;
    std::optional<long long> listed_at_;
    std::map<std::string, std::pair<double, double>> last_stat_;
};

} // namespace excubitor::memory
