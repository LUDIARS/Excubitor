// Domain: auto-fix
// Runs Claude Code once (src/auto_fix/config.ts, @ludiars/one-shot with `claude -p`): the prompt on stdin, the installed
// CLI's own sign-in, never an API key from this process's environment. Lapilli::one_shot decides the program, the model
// and the environment; CLAUDE_CLI_PATH and CLAUDE_CODE_GIT_BASH_PATH as in supervisor/emergency.
#pragma once

#include <atomic>
#include <string>

namespace excubitor::auto_fix {

struct CliRun {
    /** -1: it did not start, was ended, or ran out of time. */
    int exit_code = -1;
    std::string stdout_text;
    std::string stderr_text;
};

/** runClaudeCli: at most ten minutes. `cancel` ends it early. */
CliRun run_claude(const std::string& prompt, const std::string& cwd, const std::atomic<bool>* cancel);

} // namespace excubitor::auto_fix
