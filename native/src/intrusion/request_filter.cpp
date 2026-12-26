// Domain: intrusion
#include "intrusion/request_filter.hpp"

namespace excubitor::intrusion {

RequestFilter::RequestFilter(const Config& config, RequestFilterDeps deps)
    : allowed_countries_(config.allowed_countries), deps_(std::move(deps)), detector_(config) {}

RequestFilter::~RequestFilter() { stop(); }

Json RequestFilter::status() const {
    std::lock_guard lock(mutex_);
    Json out = Json::object();
    out["state"] = "armed";
    out["incident"] = nullptr;
    out["logging"] = record_failed_ ? "failed" : "healthy";
    return out;
}

bool RequestFilter::inspect(Access& access) {
    std::lock_guard lock(mutex_);
    if (stopping_) return false;
    const auto reason = detector_.inspect(access, deps_.policy != nullptr && deps_.policy->handles(access.service));
    if (reason) {
        record(access, 403, {"gateway", "deny", *reason});
        report(access, *reason);
        return false;
    }
    if (deps_.policy == nullptr) return true;
    access.noted = deps_.policy->inspect(access);
    if (!access.noted || access.noted->action != "deny") return true;
    record(access, 403, *access.noted);
    return false;
}

void RequestFilter::response(const Access& access, int status) {
    std::lock_guard lock(mutex_);
    std::optional<std::string> reason;
    std::optional<Decision> decision;
    if (deps_.policy == nullptr || !deps_.policy->handles(access.service)) reason = detector_.response(access, deps_.now_ms(), status);
    if (deps_.policy != nullptr) decision = deps_.policy->response(access, status);
    if (!decision) decision = access.noted;
    if (!decision) decision = Decision{"upstream", reason ? "observe" : "allow", reason ? *reason : forwarded_reason(allowed_countries_, access)};
    record(access, status, *decision);
    if (reason) report(access, *reason);
}

void RequestFilter::record(const Access& access, int status, const Decision& decision) {
    try {
        deps_.record(access, status, decision);
        record_failed_ = false;
    } catch (const std::exception&) {
        // The site stays open; that the record has a gap is told by the status.
        record_failed_ = true;
        deps_.warn("request-filter access evidence write failed");
    }
}

void RequestFilter::report(const Access& access, const std::string& reason) {
    const long long now = deps_.now_ms();
    if (notifying_ || now < next_notification_) return;
    next_notification_ = now + 60000;
    if (notification_.joinable()) notification_.join();  // It is over: notifying_ is false.
    notifying_ = true;
    notification_ = std::thread([this, access, reason] {
        try {
            deps_.notify(access, reason);
        } catch (const std::exception&) {
            deps_.warn("request-filter Discord report failed; later events may retry");
        }
        std::lock_guard lock(mutex_);
        notifying_ = false;
    });
}

void RequestFilter::stop() {
    std::thread last;
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        last = std::move(notification_);
    }
    if (last.joinable()) last.join();
}

} // namespace excubitor::intrusion
