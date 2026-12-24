// Domain: auto-fix
// What Claude Code is told, and what its branch may not hold (src/auto_fix/runner.ts, investigate.ts).
#pragma once

#include <lapilli/json.hpp>

#include <string>
#include <vector>

namespace excubitor::auto_fix {

/** The error a run is about. */
struct Problem {
    std::string error_task_id;
    /** The service as the catalog has it. */
    lapilli::Json service;
    /** "auto", or who asked. */
    std::string triggered_by;
    std::string summary;
    std::string log_excerpt;
};

/** buildPrompt: repair, commit, push. */
std::string repair_prompt(const Problem& problem, const std::string& branch);
/** buildInvestigatePrompt: read only. */
std::string investigation_prompt(const Problem& problem);

/** pickUnsafeFiles: secrets and backup files, which are never published. */
std::vector<std::string> unsafe_files(const std::vector<std::string>& files);

/** The paths of `git status --porcelain -z` (of a rename, the new name). */
std::vector<std::string> status_paths(const std::string& output);
/** The paths of `git diff --name-only -z`. */
std::vector<std::string> name_paths(const std::string& output);

} // namespace excubitor::auto_fix
