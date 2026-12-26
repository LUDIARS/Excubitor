// Domain: service-startup
// treeKill (manager.ts): end a process and everything it started.
//   Windows: `taskkill /PID <pid> /T /F`, as Node. It returns once the tree is gone; the pid is
//            not polled afterwards (Windows may already have handed it to another process).
//   POSIX:   SIGTERM to the process group (or the process), then SIGKILL after 5 s.
#pragma once

#include <chrono>
#include <stdexcept>

namespace excubitor::process {

inline constexpr std::chrono::milliseconds kTerminationGrace{5000};
inline constexpr std::chrono::milliseconds kTerminationPoll{50};

class TerminateError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** Ends the tree; a pid that is already gone is fine. Throws TerminateError when it survives. */
void tree_kill(long long pid);

/** isDetachedTreeAlive: the process group or the process still exists (Windows: the process). */
bool is_detached_tree_alive(long long pid);

#ifndef _WIN32
/** signalDetachedTree: the group first, then the process; false when neither exists. */
bool signal_detached_tree(long long pid, int signal);
#endif

} // namespace excubitor::process
