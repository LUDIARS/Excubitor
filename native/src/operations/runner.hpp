// Domain: federation
// The queue (src/federation/operations/runner.ts): requests run one at a time in the order they came, since two builds
// or restarts at once get in each other's way. The queue is the database, so it goes on after a restart of
// Excubitor. While the daily update runs, the first one waits and is tried again later.
#pragma once

#include "federation/peer_store.hpp"
#include "operations/permits.hpp"
#include "operations/store.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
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

struct RunnerDeps {
    db::SharedDatabase* database = nullptr;
    OperationStore* store = nullptr;
    Permits* permits = nullptr;
    SiteTokens* site_tokens = nullptr;
    std::function<Outcome(const Job&)> execute;
    /** recoverSelfService: the rest of a self-update after the backend came back. Throws the reason it failed. */
    std::function<void(Record&, const std::string& expected_hash, const std::atomic<bool>& stopping)> recover_self;
    std::function<std::optional<federation::RemotePeer>(const std::string& id)> find_peer;
    /** A new permission for a request that waited too long. */
    std::function<Denial(const Record&)> reauthorize;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const Json& fields)> log;
    std::chrono::milliseconds daily_retry{30'000};
};

/** Thread-safety: thread-safe (wake() and idle()), except start() and stop(), which are the owner's. Reentrancy: RunnerDeps is called without the lock held and may wake(), but never stop(): it waits for that thread. */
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
    /** False when a request is still running after `grace`: the process should then end without waiting for it. */
    bool stop(std::chrono::milliseconds grace);

private:
    /** The outcome, or nullopt while the daily update holds the slot. */
    std::optional<Outcome> run_one(const Record& operation);
    void drain();
    void settle_restarts(const std::optional<std::string>& boot_hash);
    void loop(const std::optional<std::string>& boot_hash);

    RunnerDeps deps_;
    std::atomic<bool> stopping_{false};
    std::mutex mutex_;
    std::condition_variable changed_;
    bool woken_ = false;
    bool busy_ = false;
    bool ended_ = false;
    std::optional<std::chrono::steady_clock::time_point> retry_at_;
    std::thread thread_;
};

} // namespace excubitor::operations
