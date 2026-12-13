// The managed-process registry (manager.ts: `processes`, `adopted`, desiredStates). 3b holds the
// adopted side (processes Excubitor did not spawn in this run but owns: re-adopted at boot or
// picked up by their declared port); spawned children join in 3c. Thread-safe: lifecycle
// requests for different services run on different threads.
#pragma once

#include "process/identity.hpp"

#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::process {

struct RegistryHooks {
    /** checkProcessIdentity (the OS by default). */
    std::function<IdentityCheck(long long pid, EpochMs started_at)> check_identity;
    /** updateInstanceStatus(code, 'crashed', null): the adoption turned out to be dead or recycled. */
    std::function<void(const std::string& code)> record_crashed;
};

class ProcessRegistry {
public:
    explicit ProcessRegistry(RegistryHooks hooks = {});

    enum class DesiredState { running, stopped };

    /** adoptProcess: ignored when the code is already managed; marks the service wanted running. */
    void adopt(const std::string& code, const Identity& identity);
    /** isManaged. */
    bool is_managed(const std::string& code) const;
    /** isPidManaged: a pid never belongs to two services. */
    bool is_pid_managed(long long pid) const;
    /** getManagedPid. */
    std::optional<long long> managed_pid(const std::string& code) const;
    bool is_adopted(const std::string& code) const;
    /** The adopted pid and its recorded start time. */
    std::optional<Identity> adopted_identity(const std::string& code) const;
    std::vector<std::string> adopted_codes() const;
    /** Drop an adoption (stop/kill in 3c); false when it was not adopted. */
    bool forget(const std::string& code);

    /**
     * validateManagedProcess for adoptions: true while the identity still matches or cannot be
     * read (a live process is never declared dead on an unreadable start time); on exited or
     * recycled, the adoption is dropped and recorded as crashed. An entry replaced while the
     * identity was read is never removed.
     */
    bool validate(const std::string& code);

    /** updateDesiredState: returns the new generation. */
    std::uint64_t set_desired(const std::string& code, DesiredState state);
    std::optional<DesiredState> desired(const std::string& code) const;
    /**
     * markServiceStopped: the service is wanted stopped; true when a pending restart or start
     * was cancelled by it. 3c-1 has neither (they come with spawning in 3c-2), so false.
     */
    bool mark_stopped(const std::string& code);
    std::uint64_t desired_generation(const std::string& code) const;

private:
    struct Adopted {
        Identity identity;
        std::uint64_t token = 0;
    };
    struct Desired {
        DesiredState state = DesiredState::stopped;
        std::uint64_t generation = 0;
    };

    std::uint64_t set_desired_locked(const std::string& code, DesiredState state);

    RegistryHooks hooks_;
    mutable std::mutex mutex_;
    std::map<std::string, Adopted> adopted_;
    std::map<std::string, Desired> desired_;
    std::uint64_t next_token_ = 1;
};

} // namespace excubitor::process
