// Domain: federation
// stashWorkingTree (src/update/stash.ts): puts the uncommitted changes of a service's own checkout into a git stash. It
// never fetches, restarts, pops or drops. What git printed may hold the user's words, so the steps keep the new
// stash commit's id only.
#pragma once

#include "process/exec_capture.hpp"
#include "update/steps.hpp"

#include <optional>
#include <string>
#include <vector>

namespace excubitor::operations {

std::vector<update::StepResult> stash_working_tree(const std::string& work_dir, const std::string& operation_id,
                                                   const std::optional<std::string>& workspace_root, const process::ExecCapture& exec);

} // namespace excubitor::operations
