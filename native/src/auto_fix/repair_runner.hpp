// Domain: auto-fix
// The runs of Claude Code on an error task (src/auto_fix/runner.ts, investigate.ts), each written to auto_fix_runs:
//   fix          a branch of its own, the CLI, a commit, a push and (auto_fix.create_pr) a pull request, then the
//                service is restarted through the supervisor and its health asked for up to 90 seconds
//   investigate  the CLI reads and answers; what it changed although it must not is noted, never undone
// A repair commits everything it finds and pushes it, so it begins only in a checkout without changes of its own.
// One run of each kind at a time for a service, and only for services with auto_fix.enabled. Both wait for the end.
// Other than Node: the note about a changed worktree stays (Node wrote the CLI's stderr over it) and is only about what
// changed during the run; the files of the branch are listed one by one before the push.
#pragma once

#include "auto_fix/claude_cli.hpp"
#include "auto_fix/prompts.hpp"
#include "db/shared_database.hpp"
#include "process/exec_capture.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>

namespace excubitor::auto_fix {

struct RunnerDeps {
    db::SharedDatabase* database = nullptr;
    /** git and gh. */
    process::ExecCapture exec;
    std::function<CliRun(const std::string& prompt, const std::string& cwd)> claude;
    /** controlServiceViaLocalTool(service, 'restart', 'auto-fix'). */
    std::function<lapilli::Json(const std::string& code)> restart;
    /** A GET of the service's health address: 2xx. */
    std::function<bool(const std::string& url)> healthy;
    /** Waits; false when this process is ending. */
    std::function<bool(std::chrono::milliseconds)> sleep;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

struct RunEnd {
    std::string run_id;
    /** "succeeded" or "failed" */
    std::string state;
};

/** The same kind of run is under way for this service. */
class InFlight : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** There are changes in the checkout that nobody has committed: a repair would publish them as its own. */
class CheckoutDirty : public std::runtime_error {
public:
    CheckoutDirty() : std::runtime_error("the checkout has uncommitted changes; commit or stash them first") {}
};

/** Thread-safety: thread-safe (one repair a service at a time; RunnerDeps is called from several threads at once). Reentrancy: a run of the same service from inside RunnerDeps is refused, not waited for. */
class RepairRunner {
public:
    explicit RepairRunner(RunnerDeps deps) : deps_(std::move(deps)) {}

    /** runAutoFix. Throws CheckoutDirty, InFlight, or std::runtime_error for the rest, when no run can begin. */
    RunEnd fix(const Problem& problem);
    /** runInvestigation. Likewise. */
    RunEnd investigate(const Problem& problem);
    /** Ends the runs that an earlier process left under way, as failed. For the start, before any run. Returns how many. */
    int end_interrupted();

private:
    struct Turn;
    /** HEAD and what `git status` lists; both empty outside a repository. */
    struct Checkout {
        std::string head;
        std::string changes;
    };

    std::string git(const std::vector<std::string>& args, const std::string& cwd) const;
    std::string command(const std::string& program, const std::vector<std::string>& args, const std::string& cwd) const;
    std::vector<std::string> changed_files(const std::string& cwd, const std::string& start) const;
    void publish(const Problem& problem, const std::string& run_id, const std::string& branch, const std::string& cwd) const;
    std::string verify(const lapilli::Json& service) const;
    Checkout checkout(const std::string& cwd) const;
    std::string trespass(const std::string& cwd, const Checkout& before, const std::string& run_id) const;
    void set(const std::string& run_id, const std::string& assignments, std::vector<db::Value> values) const;
    void end_failed(const std::string& run_id, const std::string& error) const;
    void mark_task(const std::string& task_id, const std::string& state, const std::string& run_id) const;

    RunnerDeps deps_;
    std::mutex mutex_;
    std::set<std::string> fixing_;
    std::set<std::string> investigating_;
};

/** A GET answered with 2xx within three seconds. */
bool answers_ok(const std::string& url, const std::atomic<bool>* cancel);

/** Where the CLI works: auto_fix.working_dir, else cwd, else the directory of compose_file. */
std::optional<std::string> working_directory(const lapilli::Json& service);

} // namespace excubitor::auto_fix
