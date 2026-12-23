// A long-running child read line by line while it runs (src/netwatch/tshark-process.ts). lapilli::process::run waits
// for a child's end instead. Its last lines on stderr are kept for the reason of its end. The child ends with
// this object, and on Windows also with this process (Job Object).
#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::process {

struct LineChildExit {
    /** Unset when a signal ended it. */
    std::optional<int> code;
    /** "SIGTERM"; empty without one. */
    std::string signal;
};

struct LineChildOptions {
    /** A path, or a name looked up on PATH. */
    std::string program;
    std::vector<std::string> args;
    /** Called on the child's own thread; without the line break. */
    std::function<void(const std::string& line)> on_line;
    /** Once, after the last line. Must not destroy the LineChild. */
    std::function<void(const LineChildExit& exit)> on_exit;
};

class LineChild {
public:
    explicit LineChild(LineChildOptions options);
    /** Ends the child and waits for it. */
    ~LineChild();
    LineChild(const LineChild&) = delete;
    LineChild& operator=(const LineChild&) = delete;

    /** Throws std::runtime_error ("spawn tshark ENOENT"). */
    void start();
    /** Asks the child to end; on_exit tells when it has. */
    void stop();
    [[nodiscard]] std::optional<long long> pid() const;
    /** Up to 20 lines, oldest first. */
    [[nodiscard]] std::vector<std::string> error_tail() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace excubitor::process
