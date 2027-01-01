// Domain: service-chain
// @spec サービスの作業チェーン / 受け付けてから答えるまで
// The threads that do the work of chains: ServiceChains wants `run` back at once, so what waits for a file or a network goes
// here, a thread each. What limits how many run at once is the operation's own.
#pragma once

#include <atomic>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <thread>

namespace excubitor::chain {

/** Thread-safety: thread-safe, except stop() and the destructor, which are the owner's. Reentrancy: the work is called without the lock held. */
class ChainWork {
public:
    ChainWork() = default;
    ~ChainWork() { stop(); }
    ChainWork(const ChainWork&) = delete;
    ChainWork& operator=(const ChainWork&) = delete;

    /** `work` must not throw. After stop() it is dropped: its chain ends as `interrupted` after the next start. */
    void start(std::function<void(const std::atomic<bool>& stopping)> work);
    /** Tells the work under way to stop and waits for it. */
    void stop();

private:
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    /** Takes out what is over. The lock is held. */
    std::list<Worker> over();

    std::mutex mutex_;
    std::list<Worker> workers_;
    std::atomic<bool> stopping_ = false;
};

} // namespace excubitor::chain
