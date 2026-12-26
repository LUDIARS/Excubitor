// Domain: service-startup
// A child whose bytes are read while it runs, with its own environment and its input written as it comes. lapilli::process::run
// waits for a child's end and keeps everything instead. The child ends with this object, and on Windows also with this process (Job Object).
#pragma once

#include <lapilli/process.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::process {

struct ChildExit {
    /** Unset when a signal ended it. */
    std::optional<int> code;
    /** "SIGTERM"; empty without one. */
    std::string signal;
};

struct PipedChildOptions {
    /** A path, or a name looked up on PATH. */
    std::string program;
    std::vector<std::string> args;
    /** Unset: this process's own folder. */
    std::optional<std::string> cwd;
    /** All of its environment; unset: this process's own. */
    std::optional<lapilli::process::EnvList> env;
    /** Each called on a thread of its own, with what came. */
    std::function<void(std::string_view bytes)> on_output;
    std::function<void(std::string_view bytes)> on_error;
    /** Called on a thread of its own until it gives nothing back; then the child's input is closed. Unset: no input. */
    std::function<std::string()> input;
    /** Once, after the last bytes. Must not destroy the child. */
    std::function<void(const ChildExit& exit)> on_exit;
};

class PipedChild {
public:
    explicit PipedChild(PipedChildOptions options);
    /** Ends the child and waits for it. */
    ~PipedChild();
    PipedChild(const PipedChild&) = delete;
    PipedChild& operator=(const PipedChild&) = delete;

    /** Throws std::runtime_error ("spawn tshark ENOENT"). */
    void start();
    /** Asks the child to end; on_exit tells when it has. */
    void stop();
    /** Ends it at once, with what it started. */
    void kill();
    [[nodiscard]] std::optional<long long> pid() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace excubitor::process
