// Domain: service-startup
// The managed-process registry (manager.ts: `processes`, `adopted`, spawnReservations,
// spawnSettlements, restartTimers, desiredStates):
//   - adopted: processes Excubitor did not spawn in this run but owns (re-adopted at boot, picked up
//     by their declared port, or started outside the supervisor's job on Windows), held by pid and
//     start time;
//   - children: processes this supervisor spawned as its own children (POSIX), with their exit;
//   - reservations: a start in progress, and what waiting callers learn when it settles;
//   - pending restarts and the desired state with its generation, so a stop or a newer request
//     cancels older work.
// Thread-safe: lifecycle requests, exit watchers and restart timers run on different threads.
#pragma once

#include "process/identity.hpp"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::process {

struct RegistryHooks {
    /** checkProcessIdentity (the OS by default). */
    std::function<IdentityCheck(long long pid, EpochMs started_at)> check_identity;
    /** updateInstanceStatus(code, 'crashed', null): the adoption turned out to be dead or recycled. */
    std::function<void(const std::string& code)> record_crashed;
};

/** reserveSpawn's refusals (Node's messages). */
class ReservationError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** A child this supervisor spawned (manager.ts ManagedProcess). */
struct ChildEntry {
    long long pid = 0;
    EpochMs started_at = 0;
    long long restart_count = 0;
    bool intentional_stop = false;
    bool exited = false;
    std::uint64_t token = 0;
};

/** Thread-safety: thread-safe. Reentrancy: RegistryHooks is called without the lock held and may call back. */
class ProcessRegistry {
public:
    explicit ProcessRegistry(RegistryHooks hooks = {});

    enum class DesiredState { running, stopped };

    /** adoptProcess: ignored when the code has a spawned child; marks the service wanted running. */
    void adopt(const std::string& code, const Identity& identity);
    /** The breakaway spawn's own adoption (`adopted.set`): replaces any older adoption, keeps the generation. */
    void set_adopted(const std::string& code, const Identity& identity);
    /** isManaged: a spawned child or an adoption. */
    bool is_managed(const std::string& code) const;
    /** isPidManaged: a pid never belongs to two services. */
    bool is_pid_managed(long long pid) const;
    /** getManagedPid: the child's pid, else the adoption's. */
    std::optional<long long> managed_pid(const std::string& code) const;
    bool is_adopted(const std::string& code) const;
    /** The adopted pid and its recorded start time. */
    std::optional<Identity> adopted_identity(const std::string& code) const;
    std::vector<std::string> adopted_codes() const;
    /** Drop an adoption; false when it was not adopted. */
    bool forget(const std::string& code);
    /**
     * validateManagedProcess. A child counts while it has not exited. An adoption counts while its
     * identity still matches or cannot be read (a live process is never declared dead on an
     * unreadable start time); on exited or recycled it is dropped and recorded as crashed. An
     * entry replaced while the identity was read is never removed.
     */
    bool validate(const std::string& code);

    /** updateDesiredState: returns the new generation; a pending restart is cancelled. */
    std::uint64_t set_desired(const std::string& code, DesiredState state);
    std::optional<DesiredState> desired(const std::string& code) const;
    /** markServiceStopped: true when a pending restart or start was cancelled by it. */
    bool mark_stopped(const std::string& code);
    /** cancelServiceRestart: a new generation with the same desired state (running when unknown). */
    std::uint64_t cancel_restart(const std::string& code);
    std::uint64_t desired_generation(const std::string& code) const;
    /** isCurrentRunningGeneration. */
    bool is_current_running_generation(const std::string& code, std::uint64_t generation) const;

    /** suspendProcessRestarts: no new start or restart; every pending restart is cancelled. */
    void suspend_restarts();
    void resume_restarts();
    bool restarts_enabled() const;

    /**
     * reserveSpawn: the generation the start runs under (expected, or a new running one).
     * Throws ReservationError when shutting down, already managed or starting, or superseded.
     */
    std::uint64_t reserve(const std::string& code, std::optional<std::uint64_t> expected_generation);
    /** The start under `generation` has settled (the reservation and its settlement end). */
    void release(const std::string& code, std::uint64_t generation);
    /** retainRejectedSpawn's failure, rethrown to a stop that waited for the start. */
    void set_reservation_failure(const std::string& code, const std::string& failure);
    /** Whether a start is in progress (spawnSettlements.has). */
    bool has_reservation(const std::string& code) const;
    /** waitForPendingSpawn; returns the failure recorded on the start it waited for, if any. */
    std::optional<std::string> wait_for_pending_spawn(const std::string& code);

    /** processes.set: a new child; returns its token. */
    std::uint64_t add_child(const std::string& code, long long pid, EpochMs started_at, long long restart_count);
    std::optional<ChildEntry> child(const std::string& code) const;
    /** The child marked as stopped on purpose (killService); false when it is not the given token. */
    bool set_intentional_stop(const std::string& code, std::uint64_t token, bool value);
    /** The exit watcher: the child exited; returns the entry as it was (nullopt when replaced). */
    std::optional<ChildEntry> child_exited(const std::string& code, std::uint64_t token);
    /** Waits until the child with `token` has exited; false at the deadline. */
    bool wait_child_exit(const std::string& code, std::uint64_t token, std::chrono::milliseconds timeout);

    /** restartTimers.set: returns the timer's token. */
    std::uint64_t add_restart_timer(const std::string& code);
    /** The timer fired: true when it was still pending (and is now removed). */
    bool take_restart_timer(const std::string& code, std::uint64_t token);
    bool has_restart_timer(const std::string& code) const;
    /** Wakes the timer threads (a cancel or a shutdown). */
    void notify_timers();
    /** Waits up to `duration` or until the timer is cancelled; true when it is still pending. */
    bool wait_restart_timer(const std::string& code, std::uint64_t token, std::chrono::milliseconds duration);

private:
    struct Adopted {
        Identity identity;
        std::uint64_t token = 0;
    };
    struct Desired {
        DesiredState state = DesiredState::stopped;
        std::uint64_t generation = 0;
    };
    struct Reservation {
        std::uint64_t generation = 0;
        std::optional<std::string> failure;
    };

    std::uint64_t set_desired_locked(const std::string& code, DesiredState state);
    bool is_current_running_generation_locked(const std::string& code, std::uint64_t generation) const;

    RegistryHooks hooks_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::string, Adopted> adopted_;
    std::map<std::string, ChildEntry> children_;
    std::map<std::string, Reservation> reservations_;
    std::map<std::string, std::uint64_t> restart_timers_;
    struct SettledFailure {
        std::uint64_t generation = 0;
        std::optional<std::string> failure;
    };

    std::map<std::string, Desired> desired_;
    std::map<std::string, SettledFailure> settled_failures_;
    /** Recently exited child tokens, so a waiter that comes late still sees the exit. */
    std::vector<std::uint64_t> exited_tokens_;
    bool restarts_enabled_ = true;
    std::uint64_t next_token_ = 1;
};

} // namespace excubitor::process
