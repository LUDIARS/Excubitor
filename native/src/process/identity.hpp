// identity.ts: a pid is one of ours only if its creation time matches the recorded one (pids are
// reused). The creation time comes straight from the OS (GetProcessTimes / /proc / sysctl), not
// from a PowerShell or ps child per lookup as in Node. "Exited" is reported only when the pid is
// known to be gone; anything uncertain is "unreadable", which callers must treat as possibly alive.
#pragma once

#include <chrono>
#include <cstdint>
#include <optional>

namespace excubitor::process {

/** Milliseconds since the Unix epoch (Date#getTime()). */
using EpochMs = std::int64_t;

inline constexpr EpochMs kStartTimeToleranceMs = 5000;

struct StartProbe {
    enum class Kind { started_at, exited, unreadable };
    Kind kind = Kind::unreadable;
    EpochMs started_at = 0;
};

struct Identity {
    long long pid = 0;
    EpochMs started_at = 0;
};

struct IdentityCheck {
    enum class Result { ok, exited, recycled, unreadable };
    Result result = Result::unreadable;
    Identity identity;
};

/** isPidAlive / hasLivePid: false only when the pid is known not to exist (ESRCH). */
bool is_pid_alive(long long pid);

/** The creation time, or why it could not be read. */
StartProbe probe_start_time(long long pid);

/** checkProcessIdentity: ok within the tolerance, recycled when alive with another time. */
IdentityCheck check_identity(long long pid, EpochMs expected_started_at, EpochMs tolerance_ms = kStartTimeToleranceMs);

/** readProcessIdentity: the live pid's own creation time, without an expectation. */
std::optional<Identity> read_identity(long long pid);

} // namespace excubitor::process
