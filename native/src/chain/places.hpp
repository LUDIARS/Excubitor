// Domain: service-chain
// How many chains of one kind may be under way for each of those that ask.
#pragma once

#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace excubitor::chain {

/** Thread-safety: thread-safe. Reentrancy: calls nothing back. */
class Places {
public:
    /** Holds a place until the last copy is gone, which may be after this object. */
    using Lease = std::shared_ptr<void>;

    explicit Places(int most) : most_(most) {}

    /** Null when all of `whose` are taken. */
    [[nodiscard]] Lease take(const std::string& whose) const {
        std::lock_guard lock(state_->mutex);
        int& active = state_->active[whose];
        if (active == most_) return nullptr;
        ++active;
        return Lease(state_.get(), [state = state_, whose](void*) {
            std::lock_guard back(state->mutex);
            if (--state->active[whose] == 0) state->active.erase(whose);
        });
    }

private:
    struct State {
        std::mutex mutex;
        std::map<std::string, int> active;
    };
    const int most_;
    const std::shared_ptr<State> state_ = std::make_shared<State>();
};

} // namespace excubitor::chain
