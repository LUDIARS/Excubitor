// Domain: scanner
// SPEC-MONITOR-LIGHTWEIGHT. One pass, with all operating-system and network effects supplied
// by the owner. No timer, catalog access, or automatic activation while Node owns the scan.
#pragma once

#include "db/sqlite.hpp"
#include "process/listeners.hpp"
#include <lapilli/json.hpp>
#include <atomic>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string_view>

namespace excubitor::scanner {

using lapilli::Json;
using Millis = std::int64_t;
using Text = std::optional<std::string>;

struct Result {
    bool ok;
    std::string reason;
    Text detail = std::nullopt;
    Text reported_version = std::nullopt;
};

// The HTTP adapter must bound reads and preserve status even if body collection fails.
Result http_result(int status, std::string_view content_type, std::string_view body);
std::string reconcile_status(const Text& disk, const Text& reported);

struct Sources {
    std::function<std::vector<process::RawListener>()> listeners;
    std::function<std::vector<std::string>()> images;
    // Thread-safe adapters for active probes. Never return raw command output or credentials.
    std::function<Result(const Json&)> http;
    std::function<bool(int)> tcp;
    std::function<bool(const Json&)> command;
    std::function<Millis()> now;
};

struct Snapshot {
    std::optional<Millis> started_at, completed_at, duration_ms, interval_ms;
    // All results share completed_at as their checkedAt, including not_configured.
    std::map<std::string, Result> services;
    std::vector<std::string> transitions;
};

// Pure no-probe subset. Never enumerate ports or persist fictitious history.
Snapshot unconfigured_pass(const Json& services, Millis interval, const std::function<Millis()>& now);

class HealthPass {
public:
    // Supply an exclusive scanner connection. A failed pass leaves the previous snapshot intact.
    std::shared_ptr<const Snapshot> run(db::Database& database, const Json& catalog, Millis interval_ms,
                                        const Sources& sources);
    std::shared_ptr<const Snapshot> snapshot() const { return current_.load(); }

private:
    std::mutex writer_;
    std::atomic<std::shared_ptr<const Snapshot>> current_{std::make_shared<const Snapshot>()};
};

} // namespace excubitor::scanner
