// Domain: local-control
#pragma once
#include "supervisor/service_runner_args.hpp"
#include <string_view>
#include <stdexcept>

namespace excubitor::supervisor {
// Scheduled tasks may only launch the installed supervisor. Both installer
// variants pass the executable followed by ordinary service-runner arguments.
inline bool valid_task_arguments(const std::vector<std::string>& args) {
    try {
        (void)service_runner_environment(args,std::nullopt);
        return true;
    } catch(const std::invalid_argument&) {return false;}
}
} // namespace excubitor::supervisor
