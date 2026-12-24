// Domain: intrusion
#include "intrusion/monitor.hpp"

namespace excubitor::intrusion {

SiteCutoff::SiteCutoff(const Config& config, MonitorDeps deps)
    : site_(config.site),
      allowed_countries_(config.allowed_countries),
      deps_(std::move(deps)),
      detector_(config),
      incident_(deps_.load()),
      task_({[this] { reconcile(); }, [this] { return deps_.retry; },
             [this](const std::string&) { deps_.warn("incident reconciliation failed; ingress stays blocked"); }}) {}

SiteCutoff::~SiteCutoff() { stop(); }

std::optional<Incident> SiteCutoff::current() const {
    std::lock_guard lock(mutex_);
    return incident_;
}

Json SiteCutoff::status() const {
    const auto incident = current();
    Json out = Json::object();
    out["state"] = incident ? "blocked" : "armed";
    out["incident"] = incident ? incident->to_json() : Json(nullptr);
    return out;
}

bool SiteCutoff::blocked() const { return current().has_value(); }

void SiteCutoff::start() { task_.start(); }

void SiteCutoff::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    task_.stop();
}

bool SiteCutoff::inspect(Access& access) {
    {
        std::lock_guard lock(mutex_);
        if (stopping_ || incident_) return false;
        const auto reason = detector_.inspect(access);
        if (!reason) return true;
        try {
            deps_.record(access, 403, {"gateway", "deny", *reason});
        } catch (const std::exception&) {
            deps_.warn("trigger evidence write failed; incident latch still required");
        }
        if (!latch(access.service, access.at, *reason)) return false;
    }
    after_latch();
    return false;
}

void SiteCutoff::response(const Access& access, int status) {
    {
        std::lock_guard lock(mutex_);
        // Once closed, neither the record nor the messages grow with what still comes in.
        if (incident_) return;
        const auto reason = detector_.response(access, deps_.now_ms(), status);
        std::string trouble = reason.value_or("");
        try {
            deps_.record(access, status, {"upstream", reason ? "observe" : "allow", reason ? *reason : forwarded_reason(allowed_countries_, access)});
        } catch (const std::exception&) {
            trouble = "evidence_failure";
        }
        if (trouble.empty() || !latch(access.service, access.at, trouble)) return;
    }
    after_latch();
}

void SiteCutoff::trip(const std::string& service, long long at, const std::string& reason) {
    {
        std::lock_guard lock(mutex_);
        if (!latch(service, at, reason)) return;
    }
    after_latch();
}

bool SiteCutoff::latch(const std::string& service, long long at, const std::string& reason) {
    if (incident_) return false;
    Incident incident;
    incident.id = deps_.new_id();
    incident.site = site_;
    incident.service = service;
    incident.reason = reason;
    incident.at = at;
    incident_ = std::move(incident);
    return true;
}

void SiteCutoff::after_latch() {
    persist();
    deps_.close_connections();
    task_.wake();
}

void SiteCutoff::persist() {
    std::lock_guard lock(mutex_);
    if (!incident_) return;
    incident_->persistence_failed = false;
    try {
        deps_.save(*incident_);
    } catch (const std::exception&) {
        incident_->persistence_failed = true;
        deps_.warn("incident persistence failed; ingress stays blocked");
    }
}

void SiteCutoff::notify() {
    const auto told = current();
    if (!told || (told->notification == "sent" && told->notified_containment == told->containment)) return;
    std::string outcome = "sent";
    try {
        deps_.notify(*told);
    } catch (const std::exception&) {
        outcome = "pending";
        deps_.warn("security Discord delivery failed; retry retained");
    }
    {
        std::lock_guard lock(mutex_);
        incident_->notification = outcome;
        if (outcome == "sent") incident_->notified_containment = told->containment;
    }
    persist();
}

void SiteCutoff::reconcile() {
    {
        std::lock_guard lock(mutex_);
        if (stopping_ || !incident_) return;
    }
    persist();
    // That it is closed here is told at once, whatever becomes of the tunnels.
    notify();
    if (current()->containment != "confirmed") {
        std::string outcome = "confirmed";
        try {
            deps_.contain();
        } catch (const std::exception&) {
            outcome = "failed";
        }
        {
            std::lock_guard lock(mutex_);
            incident_->containment = outcome;
        }
        persist();
    }
    notify();
}

} // namespace excubitor::intrusion
