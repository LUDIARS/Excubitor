// Domain: service-startup
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
#include "process/terminate.hpp"

#include "process/identity.hpp"

#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <string>
#include <thread>

#ifndef _WIN32
#include <cerrno>
#include <csignal>
#include <cstring>
#include <sys/types.h>
#endif

namespace excubitor::process {

#ifdef _WIN32

bool is_detached_tree_alive(long long pid) { return is_pid_alive(pid); }

void tree_kill(long long pid) {
    if (!is_detached_tree_alive(pid)) return;
    lapilli::process::Spec spec;
    spec.argv = {"taskkill", "/PID", std::to_string(pid), "/T", "/F"};
    spec.timeout = std::chrono::milliseconds(10000);
    const lapilli::process::Result result = lapilli::process::run(spec);
    const bool ok = !result.spawn_error && !result.timed_out && result.exit_code == 0;
    if (!ok && is_pid_alive(pid)) {
        std::string detail = lapilli::text::sanitize_utf8(result.err);
        while (!detail.empty() && (detail.back() == '\n' || detail.back() == '\r')) detail.pop_back();
        if (detail.empty()) detail = "exit_code=" + std::to_string(result.exit_code);
        throw TerminateError("taskkill failed for pid=" + std::to_string(pid) + ": " + detail);
    }
}

#else

namespace {

bool wait_for_tree_exit(long long pid, std::chrono::milliseconds timeout) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (is_detached_tree_alive(pid)) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(kTerminationPoll);
    }
    return true;
}

} // namespace

bool signal_detached_tree(long long pid, int signal) {
    if (::kill(-static_cast<pid_t>(pid), signal) == 0) return true;
    if (errno != ESRCH) throw TerminateError(std::string("kill(-pid): ") + std::strerror(errno));
    if (::kill(static_cast<pid_t>(pid), signal) == 0) return true;
    if (errno != ESRCH) throw TerminateError(std::string("kill(pid): ") + std::strerror(errno));
    return false;
}

bool is_detached_tree_alive(long long pid) {
    if (::kill(-static_cast<pid_t>(pid), 0) == 0 || errno == EPERM) return true;
    return is_pid_alive(pid);
}

void tree_kill(long long pid) {
    if (!is_detached_tree_alive(pid)) return;
    signal_detached_tree(pid, SIGTERM);
    if (wait_for_tree_exit(pid, kTerminationGrace)) return;
    signal_detached_tree(pid, SIGKILL);
    if (!wait_for_tree_exit(pid, kTerminationGrace)) {
        throw TerminateError("process pid=" + std::to_string(pid) + " did not terminate");
    }
}

#endif

} // namespace excubitor::process
