// Domain: service-startup
// What a child started with fork() must not take along: a socket the parent listens on, a pipe of another
// child. Windows passes on only the handles that are named, so this is for the others.
#pragma once

#ifndef _WIN32

#include <algorithm>
#include <fcntl.h>
#include <sys/resource.h>
#ifdef __linux__
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace excubitor::process {

/** Between fork() and exec, after 0 to 2 are set: whatever else is open ends with the exec. Only calls that are allowed there. */
inline void leave_only_standard_streams() {
#if defined(__linux__) && defined(SYS_close_range)
    constexpr unsigned kCloseOnExec = 1U << 2;  // CLOSE_RANGE_CLOEXEC, which older headers lack
    if (syscall(SYS_close_range, 3U, ~0U, kCloseOnExec) == 0) return;
#endif
    // A limit far above what is ever open would make the start slow.
    constexpr rlim_t kMost = 65'536;
    rlimit limit{};
    const rlim_t end = getrlimit(RLIMIT_NOFILE, &limit) == 0 ? (std::min)(limit.rlim_cur, kMost) : kMost;
    for (int fd = 3; static_cast<rlim_t>(fd) < end; ++fd) (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
}

} // namespace excubitor::process

#endif
