// Domain: secrets
#include "secrets/reference_view.hpp"
#include "secrets/service_agent_token.hpp"
#include <algorithm>
#include <stdexcept>

namespace excubitor::secrets {

void ReferenceView::replace(const std::string& service, const std::optional<lapilli::Json>& resolved) {
    if (!is_service_code(service)) throw std::invalid_argument("invalid service");
    std::lock_guard lock(mutex_);
    auto& binding = bindings_[service];
    binding = {};
    if (!resolved || !resolved->is_object()) return;
    std::set<std::string> names;
    for (auto it = resolved->begin(); it != resolved->end(); ++it) {
        if (!it->is_string() || it.key().empty()) return;
        names.insert(it.key());
    }
    binding.keys = std::move(names);
    binding.generation = std::make_shared<const int>(0);
}

void ReferenceView::revoke(const std::string& service) {
    std::lock_guard lock(mutex_);
    bindings_.erase(service);
}

ViewDecision ReferenceView::authorize(const VerifiedCaller& caller, const std::string& service,
                                      const std::set<std::string>& requested) const {
    if (!caller.loopback || !caller.service || !is_service_code(*caller.service)) return {401, "unauthorized", {}};
    if (!is_service_code(service)) return {400, "invalid_body", {}};
    if (*caller.service != service) return {403, "service_mismatch", {}};
    std::lock_guard lock(mutex_);
    const auto it = bindings_.find(service);
    if (it == bindings_.end()) return {404, "no_mapping", {}};
    const auto& binding = it->second;
    if (!binding.generation) return {502, "fetch_failed", {}};
    if (binding.keys.empty()) return {404, "no_mapping", {}};
    if (!std::includes(binding.keys.begin(), binding.keys.end(), requested.begin(), requested.end()))
        return {403, "keys_not_bound", {}};
    Reference ref;
    ref.service_ = service;
    ref.generation_ = binding.generation;
    ref.keys_ = requested.empty() ? binding.keys : requested;
    return {200, "ok", std::move(ref)};
}

std::optional<lapilli::Json> ReferenceView::masked(const VerifiedCaller& caller, const Reference& ref) const {
    if (!caller.loopback || !caller.service || *caller.service != ref.service_) return std::nullopt;
    std::lock_guard lock(mutex_);
    const auto it = bindings_.find(ref.service_);
    if (it == bindings_.end() || !it->second.generation || it->second.generation != ref.generation_.lock())
        return std::nullopt;
    auto result = lapilli::Json::object();
    for (const auto& name : ref.keys_) result[name] = "[redacted]";
    return result;
}

} // namespace excubitor::secrets
