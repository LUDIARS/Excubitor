// Domain: network-watch
#include "netwatch/capture.hpp"

#include <stdexcept>

namespace excubitor::netwatch {
namespace {

class LineCaptureChild final : public CaptureChild {
public:
    explicit LineCaptureChild(process::LineChildOptions options) : child_(std::move(options)) {}
    void start() override { child_.start(); }
    void stop() override { child_.stop(); }
    [[nodiscard]] std::optional<long long> pid() const override { return child_.pid(); }
    [[nodiscard]] std::vector<std::string> error_tail() const override { return child_.error_tail(); }

private:
    process::LineChild child_;
};

} // namespace

std::unique_ptr<CaptureChild> make_capture_child(process::LineChildOptions options) {
    return std::make_unique<LineCaptureChild>(std::move(options));
}

void Capture::reconcile(const std::optional<CaptureSettings>& settings, const std::string& disabled_reason) {
    if (!settings) {
        stop_child();
        settings_.reset();
        state_ = "disabled";
        reason_ = disabled_reason;
        retry_at_ms_.reset();
        return;
    }
    const bool changed = !settings_ || !settings_->same_command(*settings);
    settings_ = settings;
    if (changed) {
        retry_at_ms_.reset();
        // The next call starts the new one, once the old one has ended: two at once would count packets twice.
        if (child_) return stop_child();
    }
    if (child_) {
        if (settings->restart_after_ms > 0 && started_at_ms_ && deps_.now_ms() - *started_at_ms_ >= settings->restart_after_ms) {
            const auto pid = child_->pid();
            deps_.log(30, "netwatch: rotating tshark", lapilli::Json{{"pid", pid ? lapilli::Json(*pid) : lapilli::Json(nullptr)}});
            stop_child();
        }
        return;
    }
    if (!retry_at_ms_ || deps_.now_ms() >= *retry_at_ms_) start_child();
}

void Capture::fail(const std::string& reason) {
    stop_child();
    settings_.reset();
    state_ = "failed";
    reason_ = reason;
}

void Capture::stop() {
    stop_child();
    // Nobody waits for its end: the caller destroys it, and its last calls no longer count.
    if (child_) finished_.push_back(std::move(child_));
    stopping_ = false;
    started_at_ms_.reset();
    state_ = "disabled";
    reason_ = "stopped";
}

bool Capture::line(int generation) {
    if (!child_ || generation != generation_) return false;
    state_ = "running";
    return true;
}

void Capture::start_child() {
    reason_.reset();
    stopping_ = false;
    process::LineChildOptions options;
    options.program = settings_->executable;
    options.args = settings_->args;
    options.on_line = [on_line = deps_.on_line, generation = generation_ + 1](const std::string& line) { on_line(generation, line); };
    options.on_exit = [on_exit = deps_.on_exit, generation = generation_ + 1](const process::LineChildExit& exit) { on_exit(generation, exit); };
    ++generation_;
    child_ = deps_.create(std::move(options));
    started_at_ms_ = deps_.now_ms();
    deps_.on_start();
    try {
        child_->start();
        // tshark says nothing before the first packet.
        state_ = "running";
    } catch (const std::exception& error) {
        ended(std::string("tshark を起動できない: ") + error.what());
    }
}

void Capture::stop_child() {
    if (!child_) return;
    stopping_ = true;
    child_->stop();
}

void Capture::exited(int generation, const process::LineChildExit& exit) {
    if (!child_ || generation != generation_) return;
    ended("tshark が終了した (code=" + (exit.code ? std::to_string(*exit.code) : "null") + " signal=" + (exit.signal.empty() ? "null" : exit.signal) + ")");
}

void Capture::ended(const std::string& why) {
    last_errors_ = child_->error_tail();
    finished_.push_back(std::move(child_));
    started_at_ms_.reset();
    if (stopping_) {
        stopping_ = false;
        if (state_ != "disabled" && state_ != "failed") state_ = "starting";
        return;
    }
    reason_ = last_errors_.empty() ? why : why + ": " + last_errors_.back();
    state_ = "backoff";
    retry_at_ms_ = deps_.now_ms() + settings_->retry_after_ms;
    deps_.log(40, "netwatch: tshark exited", lapilli::Json{{"reason", *reason_}});
}

CaptureStatus Capture::status() const {
    CaptureStatus out;
    out.state = state_;
    out.reason = reason_;
    if (child_) out.pid = child_->pid();
    out.started_at_ms = started_at_ms_;
    out.error_tail = child_ ? child_->error_tail() : last_errors_;
    return out;
}

std::vector<std::unique_ptr<CaptureChild>> Capture::take_finished() { return std::exchange(finished_, {}); }

} // namespace excubitor::netwatch
