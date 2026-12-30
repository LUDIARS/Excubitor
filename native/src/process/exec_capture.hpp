// Domain: service-startup
// execCapture / safeExec (src/shared/exec.ts): one short command, its exit code and output. git gets
// GIT_OPTIONAL_LOCKS=0 (a killed `git status` must not leave an index.lock behind), and on Windows a git
// command that failed on a leftover lock asks Structor to check it (process/git_lock_recovery.hpp); the
// command itself is never run twice. Not started, killed or out of time: no exit code.
#pragma once

#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::process {

struct ExecResult {
    bool ok = false;
    std::optional<long long> code;
    std::string stdout_text;
    std::string stderr_text;
};

using ExecCapture = std::function<ExecResult(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                                             std::chrono::milliseconds timeout, bool shell)>;

/** `cancel` ends a command without a shell early. */
ExecResult exec_capture(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                        std::chrono::milliseconds timeout = std::chrono::seconds(15), bool shell = false,
                        const std::atomic<bool>* cancel = nullptr);

/** safeExec: stdout, or nullopt when the command failed. */
std::optional<std::string> safe_exec(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                                     std::chrono::milliseconds timeout = std::chrono::seconds(5),
                                     const std::atomic<bool>* cancel = nullptr);

/** isGitCommand */
bool is_git_command(const std::string& command);

} // namespace excubitor::process
