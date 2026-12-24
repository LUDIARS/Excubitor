// Domain: scanner
// Who holds the ports the catalog declares (src/scanner/ports.ts buildPortReport, port-report-cache.ts,
// src/process/port-ownership.ts): ports declared twice, declared ports held while the service is not
// running, and the listeners themselves. The cache answers at once and reads the OS at most every 5 s,
// off the request's thread.
#pragma once

#include "process/listeners.hpp"

#include <lapilli/json.hpp>

#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace excubitor::monitor {

using StateByCode = std::map<std::string, std::string>;

struct ServicePortStatus {
    std::string code;
    std::string name;
    std::string role;
    long long port = 0;
    std::string state;
    bool listening = false;
    std::vector<long long> pids;
    std::vector<std::string> process_names;
    bool conflict = false;
};

struct DeclaredConflict {
    long long port = 0;
    /** "<code>:<role>" */
    std::vector<std::string> codes;
};

struct PortReport {
    std::vector<process::PortListener> listeners;
    std::vector<DeclaredConflict> declared_conflicts;
    std::vector<ServicePortStatus> services;
    bool has_conflict = false;

    [[nodiscard]] lapilli::Json to_json() const;
};

/** detectDeclaredConflicts: one port declared by several services (main / develop pairs excepted). */
std::vector<DeclaredConflict> detect_declared_conflicts(const lapilli::Json& catalog);
/** buildPortReport for these listeners. */
PortReport build_port_report(const lapilli::Json& catalog, const StateByCode& states, std::vector<process::PortListener> listeners);

struct PortReportSnapshot {
    std::shared_ptr<const PortReport> report;
    /** False for the made-up report before the first read of the OS. */
    bool listeners_observed = false;
};

struct PortReportDeps {
    std::function<std::shared_ptr<const lapilli::Json>()> catalog;
    std::function<StateByCode()> states;
    std::function<std::vector<process::PortListener>()> listeners;
    std::function<void(const std::string& error)> on_error;
    std::chrono::milliseconds max_age{5000};
};

/**
 * createPortReportProvider, without the Redis copy: this process is the only reader.
 * Thread-safety: thread-safe (snapshot()), except start() and stop(), which are the owner's. Reentrancy: PortReportDeps is called without the lock held; never stop() from it.
 */
class PortReportCache {
public:
    explicit PortReportCache(PortReportDeps deps);
    ~PortReportCache();
    PortReportCache(const PortReportCache&) = delete;
    PortReportCache& operator=(const PortReportCache&) = delete;

    /** Starts the reader thread and the first read. */
    void start();
    void stop();
    /** The last report; an old one starts a new read behind it. */
    PortReportSnapshot snapshot();

private:
    PortReportDeps deps_;
    std::mutex mutex_;
    std::condition_variable wake_;
    PortReportSnapshot current_;
    std::optional<std::chrono::steady_clock::time_point> read_at_;
    bool wanted_ = false;
    bool stopping_ = false;
    std::thread thread_;
};

enum class PortOwner { managed, unmanaged, free, unknown };
const char* port_owner_name(PortOwner owner);

struct PortOwnership {
    PortOwner owner = PortOwner::unknown;
    std::vector<long long> holder_pids;
    /** False when health_ok does not speak for this service (someone else answers, or nobody listens). */
    bool health_trusted = true;
    std::optional<std::string> reason;
};

/** classifyPortOwnership */
PortOwnership classify_port_ownership(std::optional<long long> port, std::optional<long long> managed_pid,
                                      const std::vector<process::PortListener>& listeners, std::optional<bool> health_ok, bool local);

} // namespace excubitor::monitor
