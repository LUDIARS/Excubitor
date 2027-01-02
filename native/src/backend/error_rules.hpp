// Domain: http-api
#pragma once
#include "backend/http_relay.hpp"

namespace excubitor::backend {
// After loopback browser checks. nullopt returns the request to the guarded relay.
std::optional<LocalResponse> error_rules_read(const std::string& path, bool standalone);
LocalResponse error_tasks_read(const std::string& path, std::string_view target);
} // namespace excubitor::backend
