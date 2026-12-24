// Domain: local-control
// AdoptedProcessReaper (local-control/adopted-process-reaper.ts): every few seconds, each adopted
// service (and each one this reaper is still retrying) is checked in its target's queue, so it
// never races an explicit operation. A service that should run but whose process is gone is
// started again under the actor "supervisor-adopted-recovery", at most max_restart times. The
// count is reset only when the service is seen alive again or stops being a recovery target: a
// recovery start nearly always succeeds, and resetting on it would restart without limit while a
// false "dead" verdict lasts.
#pragma once

#include "supervisor/target_queue.hpp"

#include <lapilli/json.hpp>

#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace excubitor::supervisor {

struct AdoptedReaperOptions {
    TargetQueue* queue = nullptr;
    /** SupervisorCatalogRuntime.refresh(). */
    std::function<void()> refresh_catalog = [] {};
    /** The catalog's service, if any. */
    std::function<std::optional<lapilli::Json>(const std::string& code)> service;
    std::chrono::milliseconds interval{5000};
    std::function<std::vector<std::string>()> list_adopted;
    std::function<bool(const std::string& code)> is_adopted;
    /** The service is wanted running (and no daily update runs). */
    std::function<bool(const std::string& code)> should_recover;
    /** validateManagedProcess. */
    std::function<bool(const std::string& code)> validate_managed;
    /** controlService(service, 'start', actor). */
    std::function<void(const lapilli::Json& service, const std::string& actor)> control;
    std::function<void(const std::string& message, const std::optional<std::string>& code)> on_error;
};

/** Thread-safety: thread-safe (retry_count()), except start() and close(), which are the owner's. Reentrancy: AdoptedReaperOptions is called without the lock held; never close() from it. */
class AdoptedProcessReaper {
public:
    explicit AdoptedProcessReaper(AdoptedReaperOptions options);
    ~AdoptedProcessReaper();
    AdoptedProcessReaper(const AdoptedProcessReaper&) = delete;
    AdoptedProcessReaper& operator=(const AdoptedProcessReaper&) = delete;

    /** Starts the periodic checks (once). */
    void start();
    /** Stops them, waits for a running check, and forgets the retry counts. */
    void close();
    /** One round over the adopted and retrying services; the candidates run in parallel. */
    void run_once();

    /** The recovery starts made so far for `code` (tests). */
    int retry_count(const std::string& code) const;

private:
    void loop();
    void reap(const std::string& code);
    void report(const std::string& message, const std::optional<std::string>& code) const;

    AdoptedReaperOptions options_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::map<std::string, int> retry_counts_;
    bool stopped_ = true;
    std::thread thread_;
};

} // namespace excubitor::supervisor
