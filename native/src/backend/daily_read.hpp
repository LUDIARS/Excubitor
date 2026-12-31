// Domain: http-api
#pragma once
#include "backend/http_relay.hpp"

namespace excubitor::backend {
// Only after the existing loopback browser and forwarding guards.
std::optional<LocalResponse> daily_read(const std::string& path,bool standalone);
}
