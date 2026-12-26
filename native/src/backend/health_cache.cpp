// Domain: http-api
#include "backend/health_cache.hpp"

#include "process/service_version.hpp"

#include <lapilli/crypto.hpp>

namespace excubitor::backend {

using lapilli::Json;

HealthCache::HealthCache(HealthIdentity identity, std::function<std::string()> now_iso, int failure_limit)
    : identity_(std::move(identity)), now_iso_(std::move(now_iso)), failure_limit_(failure_limit) {}

void HealthCache::set_version(const std::string& version) {
    std::lock_guard lock(mutex_);
    version_ = process::normalized_version_component(Json(version)).value_or("unknown");
}

void HealthCache::record(bool node_answered, long long node_pid) {
    const std::string now = now_iso_();
    std::lock_guard lock(mutex_);
    node_pid_ = node_pid;
    checked_at_ = now;
    if (node_answered) {
        ready_ = true;
        failures_ = 0;
        return;
    }
    if (++failures_ >= failure_limit_) ready_ = false;
}

void HealthCache::set_monitor_checked_at(const std::string& time) {
    std::lock_guard lock(mutex_);
    monitor_checked_at_ = time;
}

HealthAnswer HealthCache::answer() const {
    std::lock_guard lock(mutex_);
    Json body = Json::object();
    body["ok"] = ready_;
    body["service"] = "excubitor";
    body["version"] = version_;
    body["pid"] = identity_.pid;
    const bool digest = identity_.instance_token && identity_.instance_digest_only;
    body["instance_token"] = identity_.instance_token && !digest ? Json(*identity_.instance_token) : Json(nullptr);
    if (digest) body["instance_sha256"] = lapilli::crypto::sha256_hex(*identity_.instance_token);
    body["safe_mode"] = identity_.mode.safe;
    body["log_safe_mode"] = identity_.mode.log_safe;
    body["started_at"] = identity_.started_at;
    body["node_pid"] = node_pid_ > 0 ? Json(node_pid_) : Json(nullptr);
    body["node_ready"] = ready_;
    body["node_checked_at"] = checked_at_ ? Json(*checked_at_) : Json(nullptr);
    body["monitor_checked_at"] = monitor_checked_at_ ? Json(*monitor_checked_at_) : Json(nullptr);
    if (!ready_) body["error"] = "node_backend_not_ready";
    return {ready_ ? 200 : 503, lapilli::json::stringify(body)};
}

HealthAnswer HealthCache::liveness() const {
    std::lock_guard lock(mutex_);
    Json body = Json::object();
    body["ok"] = ready_;
    body["service"] = "excubitor";
    body["version"] = version_;
    return {ready_ ? 200 : 503, lapilli::json::stringify(body)};
}

} // namespace excubitor::backend
