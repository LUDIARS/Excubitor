// Domain: local-control
#include "supervisor/target_queue.hpp"

namespace excubitor::supervisor {

TargetQueue::Turn::Turn(TargetQueue& queue, const std::string& target) : queue_(queue), target_(target) {
    std::unique_lock lock(queue_.mutex_);
    Lane& lane = queue_.lanes_[target_];
    const std::uint64_t ticket = lane.next_ticket++;
    queue_.changed_.wait(lock, [&] { return queue_.lanes_[target_].serving == ticket; });
}

TargetQueue::Turn::~Turn() {
    {
        std::lock_guard lock(queue_.mutex_);
        Lane& lane = queue_.lanes_[target_];
        lane.serving += 1;
        if (lane.serving == lane.next_ticket) queue_.lanes_.erase(target_);
    }
    queue_.changed_.notify_all();
}

std::unique_ptr<TargetQueue::Turn> TargetQueue::try_turn(const std::string& target) {
    std::lock_guard lock(mutex_);
    if (lanes_.contains(target)) return nullptr;
    lanes_[target].next_ticket = 1;
    return std::unique_ptr<Turn>(new Turn(*this, target, Turn::Taken{}));
}

void TargetQueue::drain() {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return lanes_.empty(); });
}

} // namespace excubitor::supervisor
