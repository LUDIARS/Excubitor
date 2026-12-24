// Domain: service-startup
#include "process/line_child.hpp"

#include <lapilli/text.hpp>

#include <deque>
#include <mutex>
#include <string_view>

namespace excubitor::process {
namespace {

constexpr std::size_t kErrorLines = 20;
/** A line longer than this is dropped: nothing read here writes such a one. */
constexpr std::size_t kLongestLine = 1u << 20;

/** Cuts what comes into lines. */
class LineCutter {
public:
    explicit LineCutter(std::function<void(const std::string& line)> on_line) : on_line_(std::move(on_line)) {}
    void take(std::string_view bytes) {
        for (const char byte : bytes) {
            if (byte == '\n') finish();
            else if (pending_.size() < kLongestLine) pending_ += byte;
            else too_long_ = true;
        }
    }
    void end() {
        if (!pending_.empty()) finish();
    }

private:
    void finish() {
        if (pending_.ends_with('\r')) pending_.pop_back();
        if (!too_long_) on_line_(lapilli::text::sanitize_utf8(pending_));
        pending_.clear();
        too_long_ = false;
    }

    std::function<void(const std::string& line)> on_line_;
    std::string pending_;
    bool too_long_ = false;
};

} // namespace

struct LineChild::Impl {
    mutable std::mutex mutex;
    std::deque<std::string> errors;
    LineCutter output;
    LineCutter error;
    PipedChild child;

    explicit Impl(LineChildOptions options)
        : output(std::move(options.on_line)), error([this](const std::string& line) { remember(line); }), child(piped(options)) {}

    PipedChildOptions piped(LineChildOptions& given) {
        PipedChildOptions options;
        options.program = given.program;
        options.args = given.args;
        options.on_output = [this](std::string_view bytes) { output.take(bytes); };
        options.on_error = [this](std::string_view bytes) { error.take(bytes); };
        options.on_exit = [this, on_exit = given.on_exit](const ChildExit& exit) {
            output.end();
            error.end();
            on_exit(exit);
        };
        return options;
    }
    void remember(const std::string& line) {
        std::string text = lapilli::text::js_trim(line);
        if (text.empty()) return;
        std::lock_guard lock(mutex);
        errors.push_back(std::move(text));
        if (errors.size() > kErrorLines) errors.pop_front();
    }
};

LineChild::LineChild(LineChildOptions options) : impl_(std::make_unique<Impl>(std::move(options))) {}
LineChild::~LineChild() = default;
void LineChild::start() { impl_->child.start(); }
void LineChild::stop() { impl_->child.stop(); }
std::optional<long long> LineChild::pid() const { return impl_->child.pid(); }

std::vector<std::string> LineChild::error_tail() const {
    std::lock_guard lock(impl_->mutex);
    return {impl_->errors.begin(), impl_->errors.end()};
}

} // namespace excubitor::process
