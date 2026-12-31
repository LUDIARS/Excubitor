// Domain: http-api
#pragma once
#include "process/port_cache.hpp"

namespace excubitor::backend {
// Worker only. Inputs must belong to one authorized scope. The path and host
// come from the owner, never from an MCP request. epoch_ms is wall time,
// distinct from the monotonic captured_ms used to expire both projections.
process::PortCapture service_capture(const std::string& path, std::int64_t epoch_ms,
                                     std::string hostname, process::PortCapture batch);
}
