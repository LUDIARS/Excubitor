// Domain: network-watch
// Keeps one tshark running as the settings ask (src/netwatch/capture-supervisor.ts): starts it, stops it, waits after an
// unexpected end and starts it anew from time to time. The caller holds one lock around every call,
// those from the child's thread included.
#pragma once

#include "netwatch/settings.hpp"
#include "process/line_child.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::netwatch {

/** process::LineChild, or a test's stand-in. */
class CaptureChild {
public:
    virtual ~CaptureChild() = default;
    virtual void start() = 0;
    virtual void stop() = 0;
    [[nodiscard]] virtual std::optional<long long> pid() const = 0;
    [[nodiscard]] virtual std::vector<std::string> error_tail() const = 0;
};
using CaptureFactory = std::function<std::unique_ptr<CaptureChild>(process::LineChildOptions options)>;
std::unique_ptr<CaptureChild> make_capture_child(process::LineChildOptions options);

struct CaptureStatus {
    /** disabled, starting, running, backoff or failed */
    std::string state = "disabled";
    std::optional<std::string> reason;
    std::optional<long long> pid;
    std::optional<long long> started_at_ms;
    std::vector<std::string> error_tail;
};

struct CaptureDeps {
    CaptureFactory create;
    /** From the child's thread, without the caller's lock: the caller takes it and hands them to line() and exited(). */
    std::function<void(int generation, const std::string& line)> on_line;
    std::function<void(int generation, const process::LineChildExit& exit)> on_exit;
    /** Before each start. */
    std::function<void()> on_start;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

class Capture {
public:
    explicit Capture(CaptureDeps deps) : deps_(std::move(deps)) {}

    /** Called every few seconds. Without settings the capture ends, for that reason. */
    void reconcile(const std::optional<CaptureSettings>& settings, const std::string& disabled_reason);
    /** The settings cannot be used: the capture ends. */
    void fail(const std::string& reason);
    void stop();
    /** Whether a line of this child still counts. */
    [[nodiscard]] bool line(int generation);
    void exited(int generation, const process::LineChildExit& exit);
    [[nodiscard]] CaptureStatus status() const;
    /** Children that ended (or that nobody waits for any more), to be destroyed without the lock. */
    std::vector<std::unique_ptr<CaptureChild>> take_finished();

private:
    void start_child();
    void stop_child();
    void ended(const std::string& why);

    CaptureDeps deps_;
    std::unique_ptr<CaptureChild> child_;
    std::vector<std::unique_ptr<CaptureChild>> finished_;
    int generation_ = 0;
    std::optional<CaptureSettings> settings_;
    std::string state_ = "disabled";
    std::optional<std::string> reason_;
    std::optional<long long> started_at_ms_;
    std::optional<long long> retry_at_ms_;
    std::vector<std::string> last_errors_;
    /** An end that was asked for is no failure. */
    bool stopping_ = false;
};

} // namespace excubitor::netwatch
