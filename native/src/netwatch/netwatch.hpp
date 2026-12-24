// Domain: network-watch
// The traffic watch put together (src/netwatch/runtime.ts): every 5 s the settings are read again and tshark, the reading
// of the OS's connections (Windows only) and the list for Tela follow them. The routes only read what is in memory.
#pragma once

#include "monitor/periodic.hpp"
#include "netwatch/attribution.hpp"
#include "netwatch/capture.hpp"
#include "netwatch/list_view.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::netwatch {

struct NetwatchOptions {
    /** The catalog document; may throw. */
    std::function<lapilli::Json()> catalog;
    const env::Reader* env = nullptr;
    std::string root;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
    CaptureFactory create = make_capture_child;
    /** `netstat -ano`, nullopt when it failed. */
    std::function<std::optional<std::string>(const std::atomic<bool>& cancel)> read_connections;
    std::function<std::vector<ProcessRow>()> processes;
    /** The running services; this process is added here. */
    std::function<std::vector<ServiceRoot>()> service_roots;
    long long own_pid = 0;
#ifdef _WIN32
    bool windows = true;
#else
    bool windows = false;
#endif
    std::chrono::milliseconds reconcile_every{5000};
};

/** Thread-safety: thread-safe, except start() and stop(), which are the owner's. Reentrancy: now_ms is called with the lock held; NetwatchOptions must not call back. */
class Netwatch {
public:
    explicit Netwatch(NetwatchOptions options);
    ~Netwatch();

    void start();
    void stop();
    /** Brings everything in line with the settings (every 5 s on its own). */
    void reconcile();
    [[nodiscard]] NetwatchSnapshot snapshot() const;
    /** From the DNS filter; dropped while nothing was ever captured. */
    void record_dns(const DnsAnswer& answer);

private:
    void on_line(int generation, const std::string& line);
    void use_attribution(bool capturing, long long poll_ms);
    void poll_connections();
    void write_overlay();
    void drop_finished();
    [[nodiscard]] NetwatchSnapshot snapshot_locked() const;

    NetwatchOptions options_;
    mutable std::mutex mutex_;
    Capture capture_;
    /** Made when the settings of a capture are first read; keeps its size. */
    std::optional<Destinations> destinations_;
    std::optional<std::string> home_country_;
    SuspicionPolicy policy_;
    long long unparsed_ = 0;

    std::optional<OwnerAttribution> owners_;
    AttributionStatus attribution_;
    /** 0: off */
    long long poll_ms_ = 0;

    OverlaySettings overlay_;
    /** One write at a time. */
    std::mutex overlay_mutex_;
    std::string overlay_written_;

    std::atomic<bool> cancel_{false};
    monitor::PeriodicTask reconcile_task_;
    monitor::PeriodicTask poll_task_;
    monitor::PeriodicTask overlay_task_;
};

} // namespace excubitor::netwatch
