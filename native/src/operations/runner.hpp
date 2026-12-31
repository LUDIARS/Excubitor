// Domain: federation
// The queue (src/federation/operations/runner.ts): requests run in the order they came. Node runs one at a time; here those
// that are not in each other's way (update::WorkSlots) run side by side, and one that has to wait lets no later one with the
// same service or checkout pass. The queue is the database, so it goes on after a restart of Excubitor. While the daily
// update runs, all wait and are tried again later.
#pragma once

#include "federation/peer_store.hpp"
#include "operations/permits.hpp"
#include "operations/store.hpp"
#include "update/progress.hpp"
#include "update/work_slots.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace excubitor::operations {

/** One request being done. */
struct Job {
    Record operation;
    /** For the audit log: "federation:<site>" or "local". */
    std::string actor;
    /** The site that asked, where an update may come from. */
    std::optional<federation::RemotePeer> requester;
    /** Excubitor stops. */
    const std::atomic<bool>* stopping = nullptr;
    std::function<void(const StepResult&)> record;
    /** Never null. */
    update::Progress* progress = &update::Progress::none();

    /** Records the steps up to the first that failed, and returns that one. */
    std::optional<StepResult> record_all(const std::vector<StepResult>& steps) const;
};

struct Outcome {
    /** The supervisor took the restart of Excubitor itself; the next boot says how it went. */
    bool restarting = false;
    /** Unset: it was done. */
    std::optional<std::string> error;

    static Outcome failed_at(const StepResult& step);
    static Outcome failed(const std::string& error) { return {false, error}; }
};

/** Follows one request to its end. */
class Follower : public update::Progress {
public:
    /** Once, after everything else. */
    virtual void end(const Outcome& outcome) = 0;
};

struct RunnerDeps {
    db::SharedDatabase* database = nullptr;
    OperationStore* store = nullptr;
    Permits* permits = nullptr;
    SiteTokens* site_tokens = nullptr;
    std::function<Outcome(const Job&)> execute;
    update::WorkSlots* slots = nullptr;
    /** What a request keeps the others from. */
    std::function<update::Occupancy(const Record&)> occupies;
    /** Who follows it; null when no one does. */
    std::function<std::shared_ptr<Follower>(const std::string& id)> follower = [](const std::string&) { return nullptr; };
    /** recoverSelfService: the rest of a self-update after the backend came back. Throws the reason it failed. */
    std::function<void(Record&, const std::string& expected_hash, const std::atomic<bool>& stopping, update::Progress&)> recover_self;
    /** Who follows a request that goes on after the restart; null when no one does. */
    std::function<std::shared_ptr<Follower>(const Record&, const std::atomic<bool>& stopping)> resumed = [](const Record&, const std::atomic<bool>&) { return nullptr; };
    std::function<std::optional<federation::RemotePeer>(const std::string& id)> find_peer;
    /** A new permission for a request that waited too long. */
    std::function<Denial(const Record&)> reauthorize;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const Json& fields)> log;
    std::chrono::milliseconds daily_retry{30'000};
    /** The wait before a request is tried again that something outside the queue keeps from its checkout. */
    std::chrono::milliseconds blocked_retry{2'000};
};

/** Thread-safety: thread-safe (wake() and idle()), except start() and stop(), which are the owner's. Reentrancy: RunnerDeps is called without the lock held, `execute` from a thread of each request, and may wake(), but never stop(): it waits for them. */
class OperationRunner {
public:
    explicit OperationRunner(RunnerDeps deps) : deps_(std::move(deps)) {}
    ~OperationRunner();
    OperationRunner(const OperationRunner&) = delete;
    OperationRunner& operator=(const OperationRunner&) = delete;

    /**
     * Once at the start: what was running when Excubitor stopped has failed; a restart of Excubitor itself is judged by
     * the commit that runs now; then the queue goes on.
     */
    void start(const std::optional<std::string>& boot_hash);
    /** A new row is in the queue. */
    void wake();
    /** Waits until nothing is running or waiting to run (for tests). */
    void idle();
    /** Starts no more. False when a request is still running after `grace`: the process should then end without waiting for it. */
    bool stop(std::chrono::milliseconds grace);

private:
    struct Worker {
        std::thread thread;
        std::shared_ptr<std::atomic<bool>> done;
    };
    /** Starts what can run now. */
    void dispatch();
    /** False while the daily update keeps every request waiting. */
    bool begin(const Record& operation, update::WorkSlots::Lease lease);
    /** Returns what tells its follower the end. */
    [[nodiscard]] std::function<void()> run(const Record& operation);
    [[nodiscard]] Outcome outcome_of(const Record& operation, Follower* follower);
    void settle_restarts(const std::optional<std::string>& boot_hash);
    void loop(const std::optional<std::string>& boot_hash);

    RunnerDeps deps_;
    std::atomic<bool> stopping_{false};
    std::mutex mutex_;
    std::condition_variable changed_;
    bool woken_ = false;
    /** The queue is being looked at. */
    bool busy_ = false;
    bool ended_ = false;
    std::size_t running_ = 0;
    /** Excubitor restarts itself: the next process goes on with the queue. */
    bool handed_over_ = false;
    std::list<Worker> workers_;
    std::optional<std::chrono::steady_clock::time_point> retry_at_;
    std::thread thread_;
};

} // namespace excubitor::operations
