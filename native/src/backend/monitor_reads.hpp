// Domain: http-api
#pragma once

#include "backend/http_relay.hpp"
#include <lapilli/json.hpp>
#include <optional>
#include <vector>

namespace excubitor::backend {

// Only the owner of a completed scan publishes this projection. No request-time OS scan.
struct MonitorProcess {
    std::int64_t pid, ppid, rss;
    std::optional<double> cpu_ms{};
    std::string name{};
    std::optional<std::int64_t> started_at{};
    std::string command_line{};
};
struct MonitorSnapshot {
    std::int64_t sampled_at;
    std::vector<MonitorProcess> processes;
};
struct MetricResponse {
    int status;
    std::string status_text, body;
};

// Providers are scoped to a single local catalog. An absent provider leaves
// ownership with the relay. nullopt from an installed provider means failure.
struct MonitorReads {
    std::function<std::shared_ptr<const MonitorSnapshot>()> snapshot;
    std::function<std::int64_t()> now_ms;
    std::shared_ptr<const lapilli::Json> catalog;
    // Only a registered loopback port and a fixed, query-filtered target.
    std::function<std::optional<MetricResponse>(std::uint16_t, const std::string&)> fetch;
    std::optional<LocalResponse> read(const LocalRequest& request) const;
};

// Single isolated service only. The caller must verify the same running
// registration before and after each request. No implicit catalog discovery.
std::shared_ptr<const MonitorReads> bind_function_metrics(
    std::string code, std::uint16_t port, std::function<bool()> still_owned);
} // namespace excubitor::backend
