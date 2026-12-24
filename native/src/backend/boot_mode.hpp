// Domain: http-api
// The boot modes of the Excubitor backend (src/safe-mode.ts), decided once at startup from the
// environment and the command line. /health and /api/v1/system report them.
//   service mode   EXCUBITOR_SERVICE_MODE=1 or --service (what the supervisor starts)
//   safe mode      EXCUBITOR_SAFE_MODE=1 or --safe, never in service mode
//   log safe mode  EXCUBITOR_LOG_SAFE_MODE=1 or --no-logs: no log tailing, detection or compaction
#pragma once

#include "common/env.hpp"

#include <string>
#include <vector>

namespace excubitor::backend {

struct BootMode {
    bool service = false;
    bool safe = false;
    bool log_safe = false;
};

/** detectServiceMode / detectSafeMode / detectLogSafeMode. `args` is the command line without argv[0]. */
BootMode detect_boot_mode(const env::Reader& env, const std::vector<std::string>& args);

} // namespace excubitor::backend
