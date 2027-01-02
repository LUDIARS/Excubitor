// Domain: resource-monitoring
#pragma once
#include <lapilli/json.hpp>
#include <cmath>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

namespace excubitor::memory {

// One supervisor lifetime, in-process only. Never store the raw catalog,
// export a policy over status IPC or infer its freshness from service rows.
class SummaryCatalog {
    using Json = lapilli::Json;
    mutable std::mutex mutex_;
    std::shared_ptr<const Json> current_;
    const std::string database_;
    bool expired_ = false;
public:
    explicit SummaryCatalog(std::string database) : database_(std::move(database)) {}

    static Json project(const Json& catalog) {
        constexpr double mib = 1024 * 1024;
        const auto& global = catalog.at("memory_monitor");
        auto policy = [](const Json& config) {
            const double ms = config.value("leak_window_min",60.) * 60000.;
            const double threshold = config.value("leak_threshold_mb_per_hr",50.) * mib;
            if (!(ms > 0 && ms < 9e18) || !std::isfinite(threshold)) throw std::invalid_argument("invalid memory policy");
            return Json{{"window",static_cast<std::int64_t>(std::ceil(ms))},{"threshold",threshold}};
        };
        Json settings{{"defaults",policy(Json::object())},{"wsl",policy(global.at("wsl"))},{"services",Json::object()}};
        for (const auto& s : catalog.at("services")) {
            const auto config = s.value("memory",Json::object());
            auto entry = policy(config);
            entry["name"] = s.at("name");
            entry["docker"] = s.at("runtime")=="docker" || s.at("runtime")=="docker-compose";
            entry["rss"] = config.value("rss_budget_mb",global.at("default_service_rss_budget_mb").get<double>()) * mib;
            entry["cpu"] = config.value("cpu_budget_pct",global.at("default_service_cpu_budget_pct").get<double>());
            settings["services"][s.at("code").get<std::string>()] = std::move(entry);
        }
        return settings;
    }

    std::shared_ptr<const Json> current(const std::string& database) const {
        std::lock_guard lock(mutex_);
        return database == database_ ? current_ : nullptr;
    }

    void expire() {
        std::lock_guard lock(mutex_);
        expired_ = true;
        current_.reset();
    }

    // Input is the supervisor's validated catalog, after successful sync.
    // A failed load/sync never calls this method and keeps the last good view.
    void publish(const Json& catalog) {
        std::shared_ptr<const Json> next;
        try {
            const auto& global = catalog.at("memory_monitor");
            const auto& wsl = global.at("wsl");
            auto positive = [](const Json& value) {
                const auto n = value.get<double>();
                return std::isfinite(n) && n > 0;
            };
            if (!catalog.at("services").is_array() || !positive(global.at("default_service_rss_budget_mb")) ||
                !positive(global.at("default_service_cpu_budget_pct")) || !positive(wsl.at("leak_window_min")) ||
                !positive(wsl.at("leak_threshold_mb_per_hr"))) throw std::invalid_argument("missing summary policy");
            for (const auto& service : catalog.at("services")) {
                for (auto key : {"runtime","name","code"})
                    if (service.at(key).get_ref<const std::string&>().empty())
                        throw std::invalid_argument("invalid service");
            }
            auto settings = project(catalog);
            for (const auto& item : settings.at("services"))
                if (!positive(item.at("rss")) || !positive(item.at("cpu")) || !positive(item.at("threshold")))
                    throw std::invalid_argument("invalid service policy");
            // Evaluation is optional. A summary-only producer does not
            // establish CPU policy. Never copy raw service configuration.
            if (global.contains("cpu_alert") && global.contains("enabled") && wsl.contains("enabled")) {
                const auto& cpu = global.at("cpu_alert");
                Json evaluation{{"enabled",global.at("enabled").get<bool>()},
                                {"cpu",cpu.at("enabled").get<bool>()},{"wsl",wsl.at("enabled").get<bool>()},
                                {"ratio",cpu.at("sustained_ratio").get<double>()},
                                {"min",cpu.at("min_samples").get<double>()},
                                {"pct",cpu.at("threshold_pct").get<double>()},
                                {"ms",cpu.at("window_min").get<double>()*60000.},
                                {"wsl_ms",wsl.at("leak_window_min").get<double>()*60000.},
                                {"codes",Json::array()}};
                for (const auto& service : catalog.at("services")) {
                    const auto config = service.value("memory",Json::object());
                    if (!config.value("enabled",true)) continue;
                    const auto code = service.at("code").get<std::string>();
                    auto& item = settings.at("services").at(code);
                    item["cpu_ms"] = config.value("cpu_window_min",cpu.at("window_min").get<double>())*60000.;
                    item["cpu_pct"] = config.value("cpu_threshold_pct",cpu.at("threshold_pct").get<double>());
                    item["leak_ms"] = config.value("leak_window_min",60.)*60000.;
                    evaluation["codes"].push_back(code);
                }
                settings["evaluation"] = std::move(evaluation);
            }
            next = std::make_shared<const Json>(std::move(settings));
        } catch (const std::exception&) {
            // A committed but unusable generation supersedes the previous one.
        }
        std::lock_guard lock(mutex_);
        if (!expired_) current_ = std::move(next);
    }
};
} // namespace excubitor::memory
