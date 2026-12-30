// Domain: service-startup
// recoverGitLock (src/shared/git-lock-recovery.ts): when git says a lock file exists in this checkout,
// Structor (%LOCALAPPDATA%\Structor\bin\structor.exe) checks whether the lock is a leftover and clears it.
// git is not run again: it may already have changed something, so repeating is the caller's choice.
// Windows only; the rules here are plain text work, so they are tested everywhere.
#pragma once

#include "process/exec_capture.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::process {

struct GitLockDeps {
    /** Runs git (without recovery) or Structor. */
    std::function<ExecResult(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                             std::chrono::milliseconds timeout)> run;
    /** lstat(path).isFile() */
    std::function<bool(const std::string& path)> is_file;
    /** Where Structor is; nullopt when it cannot be. */
    std::optional<std::string> structor;
};

ExecResult recover_git_lock(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                            const ExecResult& failure, const GitLockDeps& deps);

/** structorExecutable("win32", localAppData) */
std::optional<std::string> structor_executable(const std::optional<std::string>& local_app_data);

} // namespace excubitor::process
