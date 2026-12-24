// Domain: update
// dailyCommand (src/update/daily/command.ts): one git / npm / docker / build command of the daily
// update. stdout is kept (its last 16 KiB, trimmed); stderr is read and dropped, because package
// scripts can echo credentials into it. A failure says only which command and how:
// "<command>: could not start" / "<command>: exit <code>" / "<command>: timed out". At the deadline
// the whole process tree is killed before the call returns (a build must not keep writing into a
// rollback). git runs with GIT_OPTIONAL_LOCKS=0 (spawnEnvFor).
#pragma once
#include <chrono>
#include <functional>
#include <string>
#include <vector>

namespace excubitor::daily {

using DailyCommand = std::function<std::string(const std::string& command, const std::vector<std::string>& args,
                                               const std::string& cwd, std::chrono::milliseconds timeout, bool shell)>;

constexpr std::chrono::milliseconds kDefaultCommandTimeout{60000};

/** The real runner: no shell (lapilli::process::run), or the shell (`command args...` joined by spaces). Throws. */
std::string daily_command(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                          std::chrono::milliseconds timeout, bool shell);

/** The last 16 KiB of `output`, trimmed (String#trim's whitespace in ASCII). */
std::string command_output(const std::string& output);

} // namespace excubitor::daily
