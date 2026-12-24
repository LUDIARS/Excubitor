// Domain: compute
// Google's own `colab` command (src/colab/cli.ts, cli-process.ts), google-colab-cli 0.8.0: only on macOS and Linux, only as the
// person whose sign-in it holds, never as root, and only while its update check is off. Its output stays here.
#pragma once

#include "colab/journal.hpp"

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::colab {

/**
 * When to give up: asked to stop, or a point in time (now_ms).
 * Thread-safety: thread-compatible (a value; `stop` belongs to someone else and may be set from any thread). Reentrancy: calls nothing back.
 */
struct Signal {
    const std::atomic<bool>* stop = nullptr;
    std::optional<long long> until;

    [[nodiscard]] bool aborted(long long now) const { return (stop != nullptr && *stop) || (until && now >= *until); }
    /** This one, or `ms` from now, whichever is earlier. */
    [[nodiscard]] Signal within(long long now, long long ms) const;
};

struct Command {
    /** {cliPath, osUser, ...} */
    Json cli;
    std::vector<std::string> args;
    std::string cwd;
    Signal signal;
    /** Keep stdout (at most 256 KiB), and notice stderr. */
    bool capture = false;
};

struct CommandResult {
    bool ok = false;
    std::string stdout_text;
    bool stderr_seen = false;
};

using RunCommand = std::function<CommandResult(const Command&)>;

/** runColabProcess */
CommandResult run_colab(const Command& command, long long now);

struct SessionEntry {
    std::string name;
    std::string endpoint;
};
/** parseColabSessions: nullopt when the output is not understood, or says two things at once. */
std::optional<std::vector<SessionEntry>> parse_sessions(const std::string& output);

class Cli {
public:
    Cli(RunCommand run, std::function<long long()> now_ms) : run_(std::move(run)), now_ms_(std::move(now_ms)) {}

    /** The account can be asked. */
    [[nodiscard]] bool ready(const Json& cli, const Signal& signal = {}) const;
    /** nullopt: not known, which is not the same as none. */
    [[nodiscard]] std::optional<std::vector<SessionEntry>> sessions(const Job& job, const Signal& signal) const;
    /** The endpoint of the one session with this job's name; "" for none or several. */
    static std::string named_endpoint(const Job& job, const std::vector<SessionEntry>& sessions);
    [[nodiscard]] bool allocate(const Job& job, const Signal& signal) const;
    [[nodiscard]] bool execute(const Job& job, const std::string& program, const Signal& signal) const;
    [[nodiscard]] bool download(const Job& job, const std::string& name, const std::string& file, const Signal& signal) const;
    void stop(const Job& job, const Signal& signal) const;

private:
    [[nodiscard]] CommandResult command(const Job& job, std::vector<std::string> args, const Signal& signal, std::optional<long long> timeout, bool capture = false) const;

    RunCommand run_;
    std::function<long long()> now_ms_;
};

} // namespace excubitor::colab
