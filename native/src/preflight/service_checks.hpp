// Domain: startup-preflight
// Whether one service could be started: its declaration, its places and what its launch command needs
// on disk. Reads files' existence and small text files only; nothing is run or written.
// @spec spec/feature/startup-preflight.md
#pragma once

#include "common/env.hpp"
#include "preflight/report.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace excubitor::preflight {

/**
 * The file `program` names: itself when absolute, joined to `cwd` when it has a separator, else the
 * first match on `path` (with the PATHEXT endings on Windows). nullopt when there is none.
 */
std::optional<std::string> find_program(std::string_view program, std::string_view cwd, std::string_view path);

/** service.*, path.*, launch.* and build.* for one catalog service. */
void check_launch(const Json& service, const env::Reader& env, Checks& out);

} // namespace excubitor::preflight
