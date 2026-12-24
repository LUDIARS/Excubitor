// Domain: local-control
// ControlResult (control/docker-compose.ts): what a lifecycle action on a service did.
#pragma once

#include <lapilli/process.hpp>

#include <functional>
#include <string>

namespace excubitor::supervisor {

/** ControlResult before bounding (boundControlResult). */
struct ControlResult {
    bool ok = false;
    std::string stdout_text;
    std::string stderr_text;
    long long exit_code = -1;
    std::string command;
};

/** A finite child process without a shell (lapilli::process::run; tests replace it). */
using CommandRunner = std::function<lapilli::process::Result(const lapilli::process::Spec&)>;

} // namespace excubitor::supervisor
