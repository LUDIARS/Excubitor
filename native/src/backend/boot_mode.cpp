// Domain: http-api
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
#include "backend/boot_mode.hpp"

#include <algorithm>

namespace excubitor::backend {

BootMode detect_boot_mode(const env::Reader& env, const std::vector<std::string>& args) {
    const auto flag = [&args](const char* name) { return std::find(args.begin(), args.end(), name) != args.end(); };
    const auto on = [&env](const char* name) { return env.get(name) == std::optional<std::string>("1"); };
    BootMode mode;
    mode.service = on("EXCUBITOR_SERVICE_MODE") || flag("--service");
    mode.safe = !mode.service && (on("EXCUBITOR_SAFE_MODE") || flag("--safe"));
    mode.log_safe = on("EXCUBITOR_LOG_SAFE_MODE") || flag("--no-logs");
    return mode;
}

} // namespace excubitor::backend
