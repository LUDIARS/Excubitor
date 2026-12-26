// Domain: service-chain
#include "chain/chain_work.hpp"

#include <utility>

namespace excubitor::chain {

std::list<ChainWork::Worker> ChainWork::over() {
    std::list<Worker> out;
    for (auto at = workers_.begin(); at != workers_.end();) {
        const auto next = std::next(at);
        if (at->done->load()) out.splice(out.end(), workers_, at);
        at = next;
    }
    return out;
}

void ChainWork::start(std::function<void(const std::atomic<bool>&)> work) {
    std::list<Worker> ended;
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        ended = over();
        auto done = std::make_shared<std::atomic<bool>>(false);
        workers_.push_back({std::thread([this, work = std::move(work), done]() mutable {
                                work(stopping_);
                                // What it holds goes before anyone takes it for over.
                                work = nullptr;
                                *done = true;
                            }),
                            done});
    }
    for (auto& worker : ended) worker.thread.join();
}

void ChainWork::stop() {
    std::list<Worker> left;
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        left.swap(workers_);
    }
    for (auto& worker : left) worker.thread.join();
}

} // namespace excubitor::chain
