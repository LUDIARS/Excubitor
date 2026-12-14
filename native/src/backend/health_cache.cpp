#include "backend/health_cache.hpp"

namespace excubitor::backend {

using lapilli::Json;

HealthCache::HealthCache(long long self_pid, std::optional<std::string> instance_token, int failure_limit)
    : self_pid_(self_pid), token_(std::move(instance_token)), failure_limit_(failure_limit) {}

void HealthCache::record(const std::optional<Json>& node_body, long long node_pid) {
    std::lock_guard lock(mutex_);
    node_pid_ = node_pid;
    if (node_body && node_body->is_object()) {
        body_ = *node_body;
        failures_ = 0;
        return;
    }
    if (++failures_ >= failure_limit_) body_.reset();
}

HealthAnswer HealthCache::answer() const {
    std::lock_guard lock(mutex_);
    const Json token = token_ ? Json(*token_) : Json();
    if (!body_) {
        Json body = Json::object();
        body["ok"] = false;
        body["service"] = "excubitor";
        body["error"] = "node_backend_not_ready";
        body["pid"] = self_pid_;
        body["instance_token"] = token;
        body["node_pid"] = node_pid_ > 0 ? Json(node_pid_) : Json();
        return {503, lapilli::json::stringify(body)};
    }
    Json body = *body_;
    body["pid"] = self_pid_;
    body["instance_token"] = token;
    body["node_pid"] = node_pid_ > 0 ? Json(node_pid_) : Json();
    return {200, lapilli::json::stringify(body)};
}

} // namespace excubitor::backend
