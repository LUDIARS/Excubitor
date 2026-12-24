// Domain: logging
// ProcessLogTail (src/log/process-log-tail.ts): follows data/process-logs/<code>.out.log and .err.log, the
// files a service writes to whether or not Excubitor runs. How far each was read is kept in
// .observer-offsets.json next to them, so what was written while Excubitor was down still comes in; a file
// never seen before starts from its last 1 MiB. A line counts as read only once it was published.
#pragma once

#include "log/log_bus.hpp"

#include <lapilli/json.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>

namespace excubitor::log {

struct ProcessLogTailOptions {
    std::string log_dir;
    std::function<void(const LogLine&)> publish;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
    /** A longer line is dropped. */
    std::size_t max_line_bytes = 1024 * 1024;
};

/** Not thread-safe: one thread calls it. */
class ProcessLogTail {
public:
    explicit ProcessLogTail(ProcessLogTailOptions options);

    /** The services to follow. */
    void refresh(const lapilli::Json& catalog);
    /** Reads at most 256 KiB of each file and writes the offsets down. */
    void tick();
    /** Throws when they cannot be written; the next call tries again. */
    void save_offsets();

private:
    struct Cursor {
        std::string code;
        std::string channel;
        std::string path;
        std::uint64_t read = 0;
        /** The start of a line whose end is not written yet. */
        std::string pending;
        bool skip_to_newline = false;
    };
    void drain(Cursor& cursor);
    void commit(const Cursor& cursor);

    ProcessLogTailOptions options_;
    std::string state_path_;
    std::map<std::pair<std::string, std::string>, Cursor> cursors_;
    std::map<std::string, std::uint64_t> offsets_;
    bool dirty_ = false;
};

} // namespace excubitor::log
