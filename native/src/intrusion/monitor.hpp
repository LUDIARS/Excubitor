// Domain: intrusion
// The site cutoff (src/intrusion/monitor.ts): the first suspicious request closes the whole entrance. The latch is set at once
// and stays, also when nothing can be stored; what follows (the message, the tunnels closed at Cloudflare) is tried again every
// 30 seconds until it is done. Only a person opens it again.
#pragma once

#include "intrusion/guard.hpp"
#include "intrusion/store.hpp"
#include "monitor/periodic.hpp"

#include <mutex>
#include <optional>
#include <string>

namespace excubitor::intrusion {

struct MonitorDeps {
    std::function<std::optional<Incident>()> load;
    std::function<void(const Incident& incident)> save;
    RecordAccess record;
    /** Closes the tunnels; throws when it is not sure that all of them are closed. */
    std::function<void()> contain;
    std::function<void(const Incident& incident)> notify;
    std::function<void()> close_connections;
    Warn warn;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    std::chrono::milliseconds retry{30000};
};

/** Thread-safety: thread-safe, except start() and stop(), which are the owner's. Reentrancy: MonitorDeps is called with the lock held and must not call back. */
class SiteCutoff final : public Guard {
public:
    /** Throws when the stored incident cannot be read. */
    SiteCutoff(const Config& config, MonitorDeps deps);
    ~SiteCutoff() override;

    [[nodiscard]] int rejection_status() const override { return 503; }
    [[nodiscard]] Json status() const override;
    [[nodiscard]] bool blocked() const override;
    void start() override;
    void stop() override;
    bool inspect(Access& access) override;
    void response(const Access& access, int status) override;
    void trip(const std::string& service, long long at, const std::string& reason);

private:
    /** Sets the latch; false when it is set already. */
    bool latch(const std::string& service, long long at, const std::string& reason);
    void after_latch();
    void persist();
    void notify();
    void reconcile();
    [[nodiscard]] std::optional<Incident> current() const;

    std::string site_;
    std::vector<std::string> allowed_countries_;
    MonitorDeps deps_;
    mutable std::mutex mutex_;
    Detector detector_;
    std::optional<Incident> incident_;
    bool stopping_ = false;
    monitor::PeriodicTask task_;
};

} // namespace excubitor::intrusion
