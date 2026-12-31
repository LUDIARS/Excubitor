// Domain: logging
// startFileTail (src/log/file-tail.ts): follows today's JSONL file of every service that writes Vestigium
// logs: the catalog's `log_path` folders and every folder under the shared root. It begins at the end of
// the file and goes on to the next day's file at midnight UTC.
#pragma once

#include "log/log_bus.hpp"

#include <lapilli/json.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace excubitor::log {

struct DayFileTailOptions {
    std::string logs_root;
    std::string cwd;
    std::function<void(const LogLine&)> publish;
    std::function<long long()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
};

/** Not thread-safe: one thread calls it. */
class DayFileTail {
public:
    explicit DayFileTail(DayFileTailOptions options) : options_(std::move(options)) {}

    void refresh(const lapilli::Json& catalog);
    /** Once a second; every tenth looks for new folders. */
    void tick();
    [[nodiscard]] std::vector<std::string> codes() const;

private:
    struct State {
        std::string dir;
        std::string day;
        std::uint64_t offset = 0;
        std::string pending;
    };
    void follow(const std::string& code, const std::string& dir);
    void read_more(const std::string& code, State& state);
    void publish(const std::string& code, std::string_view line);

    DayFileTailOptions options_;
    std::map<std::string, State> states_;
    unsigned ticks_ = 0;
};

} // namespace excubitor::log
