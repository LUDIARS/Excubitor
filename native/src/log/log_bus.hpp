// Domain: logging
// The log lines of every service as they come in (src/log/bus.ts, ring-buffer.ts): the last ones are kept
// in memory, per service and over all, and whoever listens gets each line.
#pragma once

#include <lapilli/json.hpp>

#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::log {

struct LogLine {
    std::string code;
    /** stdout or stderr */
    std::string channel;
    /** Epoch milliseconds. */
    long long ts = 0;
    std::string line;
};

struct BufferedLine {
    long long id = 0;
    LogLine line;
    /** trace, debug, info, warn, error, fatal; unset when the text does not say. */
    std::optional<std::string> level;

    [[nodiscard]] lapilli::Json to_json() const;
};

/** inferLevel: stderr is an error; else the first level word in the text. */
std::optional<std::string> infer_level(const std::string& channel, const std::string& line);

struct RingSizes {
    /** log_store.ring_lines_per_service / ring_lines_global */
    std::size_t per_service = 2000;
    std::size_t global = 20000;
};

/** Thread-safety: thread-safe. Reentrancy: a listener runs with listener_mutex_ held; it may read, but must not publish(), subscribe() or unsubscribe(). */
class LogBus {
public:
    using Listener = std::function<void(const LogLine&)>;

    /** Existing lines beyond the new sizes go, oldest first. */
    void configure(const RingSizes& sizes);

    /** Keeps the line and calls every listener on this thread. A listener that throws is skipped. */
    void publish(const LogLine& line);

    /** Calls `listener` for every line until unsubscribe(). */
    std::uint64_t subscribe(Listener listener);
    /** No call is running or comes later once this returns. */
    void unsubscribe(std::uint64_t id);

    /** Newest first; `codes` unset: every service. */
    [[nodiscard]] std::vector<BufferedLine> recent(const std::optional<std::set<std::string>>& codes, std::size_t limit) const;
    [[nodiscard]] std::vector<BufferedLine> recent_of(const std::string& code, std::size_t limit) const;

private:
    mutable std::mutex mutex_;
    RingSizes sizes_;
    long long next_id_ = 1;
    std::deque<BufferedLine> global_;
    std::map<std::string, std::deque<BufferedLine>> by_code_;
    std::mutex listener_mutex_;
    std::uint64_t next_listener_ = 1;
    std::map<std::uint64_t, Listener> listeners_;
};

} // namespace excubitor::log
