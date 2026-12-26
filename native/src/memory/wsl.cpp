// Domain: resource-monitoring
#include "memory/wsl.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <numeric>
#include <sstream>

namespace excubitor::memory {
namespace {

using lapilli::Json;

constexpr int kFailureLimit = 3;
constexpr long long kCooldownMs = 600000;
constexpr long long kListMs = 300000;

/** "Name:   123 kB" in bytes. */
std::optional<double> kilobytes(const std::string& raw, const std::string& name) {
    std::istringstream lines(raw);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream words(line);
        std::string key;
        double value = 0;
        std::string unit;
        if (words >> key >> value >> unit && key == name + ":" && unit == "kB") return value * 1024;
    }
    return std::nullopt;
}

} // namespace

std::vector<std::string> parse_distro_list(const std::string& raw) {
    std::string text = raw;
    std::erase(text, '\0');
    std::vector<std::string> out;
    for (std::string line : lapilli::text::js_split(text, "\n")) {
        if (line.rfind('*', 0) == 0) line.erase(0, 1);
        line = lapilli::text::js_trim(line);
        const std::string lower = lapilli::text::ascii_lower(line);
        if (line.empty() || lower.rfind("docker-desktop", 0) == 0 || lower.rfind("rancher-desktop", 0) == 0) continue;
        out.push_back(std::move(line));
    }
    return out;
}

std::optional<std::pair<double, double>> parse_meminfo(const std::string& raw) {
    const auto total = kilobytes(raw, "MemTotal");
    const auto available = kilobytes(raw, "MemAvailable");
    if (!total || !available) return std::nullopt;
    return std::pair{*total, *available};
}

std::optional<std::pair<double, double>> parse_proc_stat(const std::string& raw) {
    std::istringstream lines(raw);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream words(line);
        std::string name;
        if (!(words >> name) || name != "cpu") continue;
        std::vector<double> values;
        for (double value = 0; words >> value;) values.push_back(value);
        if (values.size() < 4 || !words.eof()) return std::nullopt;
        const double total = std::accumulate(values.begin(), values.end(), 0.0);
        const double idle = values[3] + (values.size() > 4 ? values[4] : 0);
        return std::pair{std::max(0.0, total - idle), total};
    }
    return std::nullopt;
}

std::optional<std::string> run_wsl(const std::vector<std::string>& args) {
    lapilli::process::Spec spec;
    spec.argv.push_back("wsl.exe");
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    spec.env.emplace_back("WSL_UTF8", "1");
    spec.timeout = std::chrono::seconds(8);
    const auto run = lapilli::process::run(spec);
    if (run.spawn_error || run.timed_out || run.output_overflow || run.signal != 0 || run.exit_code != 0) return std::nullopt;
    return lapilli::text::sanitize_utf8(run.out);
}

std::optional<std::string> WslSampler::probe(const std::vector<std::string>& args) {
    auto output = deps_.run(args);
    if (output) {
        failures_ = 0;
        open_until_.reset();
    } else if (++failures_ >= kFailureLimit) open_until_ = deps_.now_ms() + kCooldownMs;
    return output;
}

std::vector<std::string> WslSampler::targets(const std::vector<std::string>& distros) {
    if (!distros.empty()) return distros;
    const long long now = deps_.now_ms();
    if (listed_at_ && now - *listed_at_ < kListMs) return listed_;
    // A failed listing keeps the last one: the distributions are not gone.
    if (const auto raw = probe({"-l", "-q"})) {
        listed_ = parse_distro_list(*raw);
        listed_at_ = now;
    }
    return listed_;
}

std::vector<WslSample> WslSampler::sample(const std::vector<std::string>& distros, const std::vector<monitor::ProcEntry>* processes) {
    std::vector<WslSample> samples;
    const bool was_open = open_until_.has_value();
    if (allowed()) {
        if (was_open) deps_.log(30, "wsl probe breaker: cooldown over, trying again", Json::object());
        for (const auto& distro : targets(distros)) {
            if (!allowed()) break;
            const auto meminfo = probe({"-d", distro, "--", "cat", "/proc/meminfo"});
            const auto memory = meminfo ? parse_meminfo(*meminfo) : std::nullopt;
            if (!memory) continue;
            WslSample sample;
            sample.key = distro;
            sample.rss_bytes = std::max(0.0, memory->first - memory->second);
            sample.detail = Json{{"distro", distro}, {"totalBytes", memory->first}, {"availableBytes", memory->second}, {"side", "guest"}};
            const auto raw = probe({"-d", distro, "--", "cat", "/proc/stat"});
            if (const auto now = raw ? parse_proc_stat(*raw) : std::nullopt) {
                if (const auto last = last_stat_.find(distro); last != last_stat_.end()) {
                    const double busy = now->first - last->second.first;
                    const double total = now->second - last->second.second;
                    if (total > 0 && busy >= 0) sample.cpu_pct = lapilli::js_math::js_round(std::min(100.0, busy / total * 100) * 10) / 10;
                }
                last_stat_[distro] = *now;
            }
            samples.push_back(std::move(sample));
        }
    }
    if (!allowed()) {
        if (!was_open) {
            deps_.log(40, "wsl probe breaker: wsl.exe does not answer, the distributions are left alone for a while",
                      Json{{"consecutiveFailures", failures_}, {"cooldownMs", kCooldownMs}});
        }
        // Else the first value afterwards would be the average of the whole pause.
        last_stat_.clear();
    }
    if (processes != nullptr) {
        double bytes = 0;
        Json names = Json::array();
        for (const auto& process : *processes) {
            if (!process.name || process.rss <= 0 || lapilli::text::ascii_lower(*process.name).rfind("vmmem", 0) != 0) continue;
            bytes += process.rss;
            names.push_back(*process.name);
        }
        if (!names.empty()) samples.push_back({"vmmem", bytes, std::nullopt, Json{{"procs", names}, {"side", "host"}}});
    }
    return samples;
}

} // namespace excubitor::memory
