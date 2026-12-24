// Domain: http-api
// startRetentionLoop (src/db/retention.ts) in excubitor-backend.exe: a sweep right away, then one
// every retention.interval_min (at least a minute), while retention.enabled. The catalog is read
// again before each sweep; when that fails the last good retention settings stay.
#pragma once

#include "db/retention.hpp"

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace excubitor::backend {

struct RetentionLoopDeps {
    /** The current retention settings. Throws when the catalog cannot be read. */
    std::function<db::RetentionConfig()> load;
    /** One sweep; returns the deleted rows. Throws on a database error. */
    std::function<std::int64_t(const db::RetentionConfig&)> sweep;
    /** level (pino), message, deleted rows or the error text. */
    std::function<void(int level, const std::string& message, const std::string& detail)> log;
};

/** Thread-safety: thread-compatible (the owner's thread; tick() belongs to the loop thread after start()). Reentrancy: never stop() from RetentionLoopDeps, it waits for that thread. */
class RetentionLoop {
public:
    explicit RetentionLoop(RetentionLoopDeps deps);
    ~RetentionLoop();
    RetentionLoop(const RetentionLoop&) = delete;
    RetentionLoop& operator=(const RetentionLoop&) = delete;

    void start();
    void stop();

    /** One tick as the thread runs it; returns the delay to the next one in ms. For tests. */
    std::int64_t tick();

private:
    RetentionLoopDeps deps_;
    std::optional<db::RetentionConfig> last_good_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace excubitor::backend
