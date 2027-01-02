// Domain: http-api
// Native liveness is independent of the child. Only the background poll changes readiness.
#pragma once

#include "backend/http_relay.hpp"
#include "common/env.hpp"
#include <atomic>
#include <lapilli/json.hpp>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::process { class PortReportCache; }

namespace excubitor::backend {

struct BootInfo {
    bool service = false;
    bool safe = false;
    bool log_safe = false;
    std::string version;
    std::string node;
};

BootInfo boot_info(const env::Reader& env, bool service, bool safe, bool no_logs, const std::string& hostname);

class HealthCache {
public:
    HealthCache(long long self_pid, std::optional<std::string> instance_token, const BootInfo& boot,
                const std::string& started_at);
    [[nodiscard]] const std::string& manifest() const { return manifest_; }
    [[nodiscard]] std::string answer() const;
    /** The version this process runs, once it is known. */
    void set_version(const std::string& version);
    /** When the monitor last finished a round over the services. */
    void set_monitor_checked_at(const std::string& at);

private:
    mutable std::mutex mutex_;

    const std::string manifest_;
    lapilli::Json body_;
    int failures_ = 0;
    std::chrono::steady_clock::time_point last_success_{};
};

// Only call after the appropriate local or verified admin boundary.
LocalResponse observed_list(const process::PortReportCache& ports, std::string_view target);
struct MonitorReads;
class RecentLogs;
class MemorySummary;
class OverviewCache;
RelayOptions backend_routes(const HealthCache& health,
                            bool site_policy = false, std::string series_db = {}, bool read_only = false,
                            std::shared_ptr<MemorySummary> summary = {},
                            std::shared_ptr<OverviewCache> overview = {},
                            std::shared_ptr<const process::PortReportCache> ports = {},
                            std::shared_ptr<const MonitorReads> monitors = {},
                            std::string status_endpoint = {},
                            std::shared_ptr<const RecentLogs> logs = {}, bool error_tasks = false);

} // namespace excubitor::backend
