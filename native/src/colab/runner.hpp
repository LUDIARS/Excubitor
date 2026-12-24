// Domain: compute
// The one Colab job of this site (src/colab/runner.ts): a runtime of its own at Google, the program, its files, and in every case
// the release, which counts only once Google's list no longer has it. What a process that ended left behind is released by the
// next one, looked at every 15 seconds. Nothing is started twice.
#pragma once

#include "colab/cli.hpp"
#include "colab/journal.hpp"
#include "monitor/periodic.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace excubitor::colab {

struct RunnerOptions {
    Journal* journal = nullptr;
    RunCommand run;
    /** This site's settings ("colab" of the file); null: it runs none. */
    Json site;
    /** False in safe mode. */
    std::function<bool()> allow_launch;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const Json& fields)> log;
    std::chrono::milliseconds recover_every{15'000};
};

/** Thread-safety: thread-safe (submit(), cancel(), ready()), except start() and stop(), which are the owner's. Reentrancy: RunnerOptions is called with turn_ held and must not call back. */
class Runner {
public:
    explicit Runner(RunnerOptions options);
    ~Runner();
    Runner(const Runner&) = delete;
    Runner& operator=(const Runner&) = delete;

    /** Releases what an earlier process left, now and every 15 seconds. */
    void start();
    /** Ends the job in progress and releases it. False: that takes longer; the next process goes on with it. */
    bool stop(std::chrono::milliseconds limit);

    [[nodiscard]] const Json& site() const { return options_.site; }
    [[nodiscard]] bool enabled() const;
    std::optional<Job> get(const std::string& id) { return options_.journal->get(id); }
    std::optional<Job> active() { return options_.journal->active(); }
    /** What the last ready() found. */
    [[nodiscard]] bool last_ready() const { return ready_ && options_.allow_launch() && !closing_; }
    /** Asks the command whether it is signed in. Those who ask meanwhile get the same answer. */
    bool ready();

    struct Submission {
        std::optional<Job> job;
        bool created = false;
        int status = 0;
        std::string error;
    };
    Submission submit(const Json& request);
    std::optional<Job> cancel(const std::string& id);

private:
    struct Work {
        std::string id;
        std::atomic<bool> stop{false};
    };

    bool probe();
    /** Runs on a thread of its own; one at a time. With turn_ held. */
    void begin(const std::string& id, std::function<void(const std::atomic<bool>& stop)> work);
    void recover();
    /** With turn_ held. */
    void recover_now();
    /** With turn_ held: tells the job in progress to end. False: this job is not in progress. */
    bool interrupt(const std::string& id);
    void execute(const Job& job, const std::atomic<bool>& stop);
    /** What the program came to; throws when a step broke. */
    void run_program(const Job& job, const Signal& signal, std::string& outcome);
    void release(const Job& job);
    Job set_stop_reason(const Job& job, const std::string& reason);
    Job update(const std::string& id, const Json& changes) { return options_.journal->update(id, changes, options_.now_ms()); }

    RunnerOptions options_;
    Cli cli_;
    std::atomic<bool> closing_{false};
    std::atomic<bool> ready_{false};
    /** The process ends: nothing more is asked of Google. */
    std::atomic<bool> give_up_{false};
    /** Held from looking at the journal until the work for what it says is there. The work never takes it. */
    std::mutex turn_;
    std::mutex mutex_;
    std::condition_variable changed_;
    bool probing_ = false;
    std::uint64_t probes_ = 0;
    std::shared_ptr<Work> work_;
    std::thread worker_;
    std::unique_ptr<monitor::PeriodicTask> recovery_;
};

} // namespace excubitor::colab
