#include "process/registry.hpp"

namespace excubitor::process {

ProcessRegistry::ProcessRegistry(RegistryHooks hooks) : hooks_(std::move(hooks)) {
    if (!hooks_.check_identity) {
        hooks_.check_identity = [](long long pid, EpochMs started_at) { return check_identity(pid, started_at); };
    }
    if (!hooks_.record_crashed) hooks_.record_crashed = [](const std::string&) {};
}

void ProcessRegistry::adopt(const std::string& code, const Identity& identity) {
    std::lock_guard lock(mutex_);
    if (adopted_.count(code)) return;
    adopted_[code] = Adopted{identity, next_token_++};
    set_desired_locked(code, DesiredState::running);
}

bool ProcessRegistry::is_managed(const std::string& code) const {
    std::lock_guard lock(mutex_);
    return adopted_.count(code) > 0;
}

bool ProcessRegistry::is_pid_managed(long long pid) const {
    std::lock_guard lock(mutex_);
    for (const auto& entry : adopted_) {
        if (entry.second.identity.pid == pid) return true;
    }
    return false;
}

std::optional<long long> ProcessRegistry::managed_pid(const std::string& code) const {
    std::lock_guard lock(mutex_);
    const auto found = adopted_.find(code);
    if (found == adopted_.end()) return std::nullopt;
    return found->second.identity.pid;
}

bool ProcessRegistry::is_adopted(const std::string& code) const { return is_managed(code); }

std::optional<Identity> ProcessRegistry::adopted_identity(const std::string& code) const {
    std::lock_guard lock(mutex_);
    const auto found = adopted_.find(code);
    if (found == adopted_.end()) return std::nullopt;
    return found->second.identity;
}

std::vector<std::string> ProcessRegistry::adopted_codes() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> codes;
    for (const auto& entry : adopted_) codes.push_back(entry.first);
    return codes;
}

bool ProcessRegistry::forget(const std::string& code) {
    std::lock_guard lock(mutex_);
    return adopted_.erase(code) > 0;
}

bool ProcessRegistry::validate(const std::string& code) {
    Adopted candidate;
    {
        std::lock_guard lock(mutex_);
        const auto found = adopted_.find(code);
        if (found == adopted_.end()) return false;
        candidate = found->second;
    }
    const IdentityCheck check = hooks_.check_identity(candidate.identity.pid, candidate.identity.started_at);
    {
        std::lock_guard lock(mutex_);
        const auto found = adopted_.find(code);
        const bool same = found != adopted_.end() && found->second.token == candidate.token;
        // As Node: a match counts only for the entry that was checked (spawned children join in 3c).
        if (check.result == IdentityCheck::Result::ok) return same;
        // Replaced by reconciliation or a concurrent start while the identity was read.
        if (!same) return found != adopted_.end();
        // Unreadable is not dead: dropping it would let the reaper start a second instance.
        if (check.result == IdentityCheck::Result::unreadable) return true;
        adopted_.erase(found);
    }
    hooks_.record_crashed(code);
    return false;
}

std::uint64_t ProcessRegistry::set_desired(const std::string& code, DesiredState state) {
    std::lock_guard lock(mutex_);
    return set_desired_locked(code, state);
}

std::uint64_t ProcessRegistry::set_desired_locked(const std::string& code, DesiredState state) {
    Desired& entry = desired_[code];
    entry.state = state;
    entry.generation += 1;
    return entry.generation;
}

bool ProcessRegistry::mark_stopped(const std::string& code) {
    std::lock_guard lock(mutex_);
    set_desired_locked(code, DesiredState::stopped);
    return false;
}

std::optional<ProcessRegistry::DesiredState> ProcessRegistry::desired(const std::string& code) const {
    std::lock_guard lock(mutex_);
    const auto found = desired_.find(code);
    if (found == desired_.end()) return std::nullopt;
    return found->second.state;
}

std::uint64_t ProcessRegistry::desired_generation(const std::string& code) const {
    std::lock_guard lock(mutex_);
    const auto found = desired_.find(code);
    return found == desired_.end() ? 0 : found->second.generation;
}

} // namespace excubitor::process
