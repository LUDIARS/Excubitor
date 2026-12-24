// Domain: service-startup
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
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
    if (adopted_.count(code) || children_.count(code)) return;
    adopted_[code] = Adopted{identity, next_token_++};
    set_desired_locked(code, DesiredState::running);
}

void ProcessRegistry::set_adopted(const std::string& code, const Identity& identity) {
    std::lock_guard lock(mutex_);
    adopted_[code] = Adopted{identity, next_token_++};
}

bool ProcessRegistry::is_managed(const std::string& code) const {
    std::lock_guard lock(mutex_);
    return adopted_.count(code) > 0 || children_.count(code) > 0;
}

bool ProcessRegistry::is_pid_managed(long long pid) const {
    std::lock_guard lock(mutex_);
    for (const auto& entry : children_) {
        if (entry.second.pid == pid) return true;
    }
    for (const auto& entry : adopted_) {
        if (entry.second.identity.pid == pid) return true;
    }
    return false;
}

std::optional<long long> ProcessRegistry::managed_pid(const std::string& code) const {
    std::lock_guard lock(mutex_);
    if (const auto child = children_.find(code); child != children_.end()) return child->second.pid;
    const auto found = adopted_.find(code);
    if (found == adopted_.end()) return std::nullopt;
    return found->second.identity.pid;
}

bool ProcessRegistry::is_adopted(const std::string& code) const {
    std::lock_guard lock(mutex_);
    return adopted_.count(code) > 0;
}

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
        if (const auto child = children_.find(code); child != children_.end()) {
            if (!child->second.exited) return true;
            // The exit watcher records the exit (onExit); only the entry goes here.
            children_.erase(child);
            return false;
        }
        const auto found = adopted_.find(code);
        if (found == adopted_.end()) return false;
        candidate = found->second;
    }
    const IdentityCheck check = hooks_.check_identity(candidate.identity.pid, candidate.identity.started_at);
    {
        std::lock_guard lock(mutex_);
        const auto found = adopted_.find(code);
        const bool same = found != adopted_.end() && found->second.token == candidate.token;
        if (check.result == IdentityCheck::Result::ok) return same || children_.count(code) > 0;
        // Replaced by reconciliation or a concurrent start while the identity was read.
        if (!same) return found != adopted_.end() || children_.count(code) > 0;
        // Unreadable is not dead: dropping it would let the reaper start a second instance.
        if (check.result == IdentityCheck::Result::unreadable) return true;
        adopted_.erase(found);
    }
    hooks_.record_crashed(code);
    return false;
}

std::uint64_t ProcessRegistry::set_desired(const std::string& code, DesiredState state) {
    std::uint64_t generation = 0;
    {
        std::lock_guard lock(mutex_);
        generation = set_desired_locked(code, state);
    }
    changed_.notify_all();
    return generation;
}

std::uint64_t ProcessRegistry::set_desired_locked(const std::string& code, DesiredState state) {
    restart_timers_.erase(code);
    Desired& entry = desired_[code];
    entry.state = state;
    entry.generation += 1;
    return entry.generation;
}

bool ProcessRegistry::mark_stopped(const std::string& code) {
    bool had_pending = false;
    {
        std::lock_guard lock(mutex_);
        had_pending = restart_timers_.count(code) > 0 || reservations_.count(code) > 0;
        set_desired_locked(code, DesiredState::stopped);
    }
    changed_.notify_all();
    return had_pending;
}

std::uint64_t ProcessRegistry::cancel_restart(const std::string& code) {
    std::uint64_t generation = 0;
    {
        std::lock_guard lock(mutex_);
        const auto found = desired_.find(code);
        generation = set_desired_locked(code, found == desired_.end() ? DesiredState::running : found->second.state);
    }
    changed_.notify_all();
    return generation;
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

bool ProcessRegistry::is_current_running_generation(const std::string& code, std::uint64_t generation) const {
    std::lock_guard lock(mutex_);
    return is_current_running_generation_locked(code, generation);
}

bool ProcessRegistry::is_current_running_generation_locked(const std::string& code, std::uint64_t generation) const {
    const auto found = desired_.find(code);
    return restarts_enabled_ && found != desired_.end() && found->second.state == DesiredState::running &&
           found->second.generation == generation;
}

void ProcessRegistry::suspend_restarts() {
    {
        std::lock_guard lock(mutex_);
        restarts_enabled_ = false;
        restart_timers_.clear();
        for (auto& entry : desired_) entry.second.generation += 1;
    }
    changed_.notify_all();
}

void ProcessRegistry::resume_restarts() {
    std::lock_guard lock(mutex_);
    restarts_enabled_ = true;
}

bool ProcessRegistry::restarts_enabled() const {
    std::lock_guard lock(mutex_);
    return restarts_enabled_;
}

std::uint64_t ProcessRegistry::reserve(const std::string& code, std::optional<std::uint64_t> expected_generation) {
    std::lock_guard lock(mutex_);
    if (!restarts_enabled_) throw ReservationError("service " + code + " start canceled: supervisor is shutting down");
    if (children_.count(code) || adopted_.count(code) || reservations_.count(code)) {
        throw ReservationError("service " + code + " is already managed or being started");
    }
    const std::uint64_t generation =
        expected_generation ? *expected_generation : set_desired_locked(code, DesiredState::running);
    if (!is_current_running_generation_locked(code, generation)) {
        throw ReservationError("service " + code + " start canceled by a newer lifecycle request");
    }
    reservations_[code] = Reservation{generation, std::nullopt};
    return generation;
}

void ProcessRegistry::release(const std::string& code, std::uint64_t generation) {
    {
        std::lock_guard lock(mutex_);
        const auto found = reservations_.find(code);
        if (found == reservations_.end() || found->second.generation != generation) return;
        settled_failures_[code] = SettledFailure{generation, found->second.failure};
        reservations_.erase(found);
    }
    changed_.notify_all();
}

void ProcessRegistry::set_reservation_failure(const std::string& code, const std::string& failure) {
    std::lock_guard lock(mutex_);
    if (const auto found = reservations_.find(code); found != reservations_.end()) found->second.failure = failure;
}

bool ProcessRegistry::has_reservation(const std::string& code) const {
    std::lock_guard lock(mutex_);
    return reservations_.count(code) > 0;
}

std::optional<std::string> ProcessRegistry::wait_for_pending_spawn(const std::string& code) {
    std::unique_lock lock(mutex_);
    const auto found = reservations_.find(code);
    if (found == reservations_.end()) return std::nullopt;
    const std::uint64_t generation = found->second.generation;
    changed_.wait(lock, [&] {
        const auto current = reservations_.find(code);
        return current == reservations_.end() || current->second.generation != generation;
    });
    const auto settled = settled_failures_.find(code);
    if (settled != settled_failures_.end() && settled->second.generation == generation) return settled->second.failure;
    return std::nullopt;
}

std::uint64_t ProcessRegistry::add_child(const std::string& code, long long pid, EpochMs started_at, long long restart_count) {
    std::lock_guard lock(mutex_);
    const std::uint64_t token = next_token_++;
    // adopted 側に同 code が残っていれば、自前 spawn が真実なので除去 (manager.ts)。
    adopted_.erase(code);
    children_[code] = ChildEntry{pid, started_at, restart_count, false, false, token};
    return token;
}

std::optional<ChildEntry> ProcessRegistry::child(const std::string& code) const {
    std::lock_guard lock(mutex_);
    const auto found = children_.find(code);
    if (found == children_.end()) return std::nullopt;
    return found->second;
}

bool ProcessRegistry::set_intentional_stop(const std::string& code, std::uint64_t token, bool value) {
    std::lock_guard lock(mutex_);
    const auto found = children_.find(code);
    if (found == children_.end() || found->second.token != token) return false;
    found->second.intentional_stop = value;
    return true;
}

std::optional<ChildEntry> ProcessRegistry::child_exited(const std::string& code, std::uint64_t token) {
    std::optional<ChildEntry> entry;
    {
        std::lock_guard lock(mutex_);
        const auto found = children_.find(code);
        if (found != children_.end() && found->second.token == token) {
            found->second.exited = true;
            entry = found->second;
            children_.erase(found);
        }
        exited_tokens_.push_back(token);
        if (exited_tokens_.size() > 256) exited_tokens_.erase(exited_tokens_.begin());
    }
    changed_.notify_all();
    return entry;
}

bool ProcessRegistry::wait_child_exit(const std::string& code, std::uint64_t token, std::chrono::milliseconds timeout) {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, timeout, [&] {
        for (std::uint64_t exited : exited_tokens_) {
            if (exited == token) return true;
        }
        const auto found = children_.find(code);
        return found == children_.end() ? false : found->second.token == token && found->second.exited;
    });
}

std::uint64_t ProcessRegistry::add_restart_timer(const std::string& code) {
    std::lock_guard lock(mutex_);
    const std::uint64_t token = next_token_++;
    restart_timers_[code] = token;
    return token;
}

bool ProcessRegistry::take_restart_timer(const std::string& code, std::uint64_t token) {
    std::lock_guard lock(mutex_);
    const auto found = restart_timers_.find(code);
    if (found == restart_timers_.end() || found->second != token) return false;
    restart_timers_.erase(found);
    return true;
}

bool ProcessRegistry::has_restart_timer(const std::string& code) const {
    std::lock_guard lock(mutex_);
    return restart_timers_.count(code) > 0;
}

void ProcessRegistry::notify_timers() { changed_.notify_all(); }

bool ProcessRegistry::wait_restart_timer(const std::string& code, std::uint64_t token, std::chrono::milliseconds duration) {
    std::unique_lock lock(mutex_);
    const auto pending = [&] {
        const auto found = restart_timers_.find(code);
        return found != restart_timers_.end() && found->second == token;
    };
    changed_.wait_for(lock, duration, [&] { return !pending(); });
    return pending();
}

} // namespace excubitor::process
