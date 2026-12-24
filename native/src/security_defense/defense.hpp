// Domain: intrusion
// The daily defense watch put together (src/security-defense/runtime.ts): every minute it sees whether a look at the machine or yesterday's
// report is due, and it counts what the gateway decided.
#pragma once

#include "intrusion/detection.hpp"
#include "monitor/periodic.hpp"
#include "security_defense/host_observer.hpp"
#include "security_defense/request_policy.hpp"

#include <functional>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::security_defense {

struct DefenseOptions {
    Config config;
    std::string site;
    std::string database_path;
    HostSources sources;
    /** The report; throws when it did not arrive for certain. */
    std::function<void(const std::string& message)> send;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const Json& fields)> log;
};

/** Thread-safety: thread-safe (the reads and the policy), except start() and stop(), which are the owner's. Reentrancy: never stop() from DefenseOptions, it waits for that thread. */
class Defense {
public:
    /** Throws when the database cannot be opened. */
    explicit Defense(DefenseOptions options);
    ~Defense();

    void start();
    /** Waits for a look or a message that is under way. */
    void stop();
    /** One round (every minute on its own). */
    void tick();

    [[nodiscard]] RequestPolicy& policy() { return policy_; }
    [[nodiscard]] Baseline& baseline() { return baseline_; }
    /** One request at the gateway. Throws when it cannot be stored. */
    void count(const intrusion::Access& access, int status, const intrusion::Decision& decision);
    /** The gateway's own record could not be written. */
    void record_failed();

    /** GET /api/v1/intrusion/defense, .../reports and .../network; the last is nullopt for a day that is none. */
    [[nodiscard]] Json status();
    [[nodiscard]] Json reports();
    [[nodiscard]] std::optional<Json> network(const std::optional<std::string>& day);

private:
    void round(long long now);

    DefenseOptions options_;
    DefenseStore store_;
    Baseline baseline_;
    HostObserver observer_;
    RequestPolicy policy_;
    long long first_observed_ = 0;
    mutable std::mutex mutex_;
    std::string state_ = "starting";
    std::optional<long long> last_sample_;
    monitor::PeriodicTask task_;
};

} // namespace excubitor::security_defense
