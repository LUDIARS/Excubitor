// Domain: update
#include "update/work_slots.hpp"

#include <algorithm>

namespace excubitor::update {
namespace {

/** How often a wait for a build's place looks whether Excubitor stops. */
constexpr std::chrono::milliseconds kLook{200};

} // namespace

bool WorkSlots::fits(const Occupancy& wanted) const {
    if (alone_ || running_ >= operations_ || (wanted.alone && running_ > 0)) return false;
    return std::ranges::none_of(wanted.keys, [this](const std::string& key) { return keys_.contains(key); });
}

bool WorkSlots::has_room(const Occupancy& wanted) const {
    std::lock_guard lock(mutex_);
    return fits(wanted);
}

WorkSlots::Lease WorkSlots::take(const Occupancy& wanted) {
    std::lock_guard lock(mutex_);
    if (!fits(wanted)) return nullptr;
    keys_.insert(wanted.keys.begin(), wanted.keys.end());
    ++running_;
    alone_ = wanted.alone;
    return Lease(this, [wanted](void* owner) { static_cast<WorkSlots*>(owner)->give_back(wanted); });
}

void WorkSlots::give_back(const Occupancy& held) {
    {
        std::lock_guard lock(mutex_);
        for (const auto& key : held.keys) keys_.erase(key);
        --running_;
        if (held.alone) alone_ = false;
    }
    freed_();
}

WorkSlots::Lease WorkSlots::build(const std::atomic<bool>* stopping) {
    std::unique_lock lock(mutex_);
    while (!build_freed_.wait_for(lock, kLook, [this] { return building_ < builds_; })) {
        if (stopping != nullptr && stopping->load()) return nullptr;
    }
    ++building_;
    return Lease(this, [](void* owner) {
        auto& slots = *static_cast<WorkSlots*>(owner);
        {
            std::lock_guard give(slots.mutex_);
            --slots.building_;
        }
        slots.build_freed_.notify_all();
    });
}

} // namespace excubitor::update
