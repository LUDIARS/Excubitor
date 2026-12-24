// Domain: intrusion
// Refuses suspicious requests one by one (src/intrusion/request-filter.ts): nobody else is shut out and nothing at Cloudflare is
// changed. The first refusal in a minute is reported to Discord.
#pragma once

#include "intrusion/guard.hpp"
#include "security_defense/request_policy.hpp"

#include <limits>
#include <mutex>
#include <optional>
#include <thread>

namespace excubitor::intrusion {

struct RequestFilterDeps {
    RecordAccess record;
    /** May be null. */
    security_defense::RequestPolicy* policy = nullptr;
    /** Throws when the message could not be sent. */
    std::function<void(const Access& access, const std::string& reason)> notify;
    Warn warn;
    std::function<long long()> now_ms;
};

/** Thread-safety: thread-safe, except stop(), which is the owner's. Reentrancy: RequestFilterDeps is called with the lock held and must not call back. */
class RequestFilter final : public Guard {
public:
    RequestFilter(const Config& config, RequestFilterDeps deps);
    ~RequestFilter() override;

    [[nodiscard]] int rejection_status() const override { return 403; }
    [[nodiscard]] Json status() const override;
    [[nodiscard]] bool blocked() const override { return false; }
    void start() override {}
    void stop() override;
    bool inspect(Access& access) override;
    void response(const Access& access, int status) override;

private:
    void record(const Access& access, int status, const Decision& decision);
    void report(const Access& access, const std::string& reason);

    std::vector<std::string> allowed_countries_;
    RequestFilterDeps deps_;
    mutable std::mutex mutex_;
    Detector detector_;
    bool stopping_ = false;
    bool record_failed_ = false;
    bool notifying_ = false;
    long long next_notification_ = std::numeric_limits<long long>::min();
    std::thread notification_;
};

} // namespace excubitor::intrusion
