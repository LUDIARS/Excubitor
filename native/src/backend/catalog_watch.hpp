// Domain: http-api
// The catalog watch of the Node backend (src/catalog/watcher.ts) in excubitor-backend.exe (stage 5a-2):
// excubitor.config.yaml and every discovered excubitor.catalog.yaml. Instead of one OS watcher per
// file, the known files' size and modification time are compared every `stat_interval` (2 s), and the
// files are discovered again every `discover_interval` (15 s, Node's polling interval) so added and
// removed fragments are seen. A change fires `on_change` once the files have been still for
// `debounce` (500 ms, Node's debounce). Nothing here reads a file's content.
#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace excubitor::backend {

struct CatalogWatchDeps {
    /** The files to watch (the runtime config and the discovered fragments). Throws on failure. */
    std::function<std::vector<std::string>()> discover;
    /** "size:mtime" for a file, or a marker for missing / unreadable; anything that changes when the file does. */
    std::function<std::string(const std::string& path)> signature;
    /** Runs on a change (after the debounce). Throws are logged. */
    std::function<void()> on_change;
    std::function<void(int level, const std::string& message, const std::string& detail)> log;
    std::chrono::milliseconds stat_interval{2000};
    std::chrono::milliseconds discover_interval{15000};
    std::chrono::milliseconds debounce{500};
};

/** size and last write time of a file, "missing" when it is not there, "error:<text>" otherwise. */
std::string file_signature(const std::string& path);

/** Thread-safety: thread-compatible (the owner's thread; prime() and step() belong to the watch thread after start()). Reentrancy: never stop() from CatalogWatchDeps, it waits for that thread. */
class CatalogWatch {
public:
    using Clock = std::chrono::steady_clock;

    explicit CatalogWatch(CatalogWatchDeps deps);
    ~CatalogWatch();
    CatalogWatch(const CatalogWatch&) = delete;
    CatalogWatch& operator=(const CatalogWatch&) = delete;

    /** Takes the first snapshot (no change fires for it) and starts the thread. */
    void start();
    void stop();

    /** The first snapshot, as start() takes it. For tests. */
    void prime(Clock::time_point now);
    /**
     * One pass at `now`: discover when due, compare the signatures, fire when a change has been still
     * for the debounce. Returns true when on_change ran. For tests; the thread calls it.
     */
    bool step(Clock::time_point now);
    /** How long the thread waits before the next step. */
    [[nodiscard]] std::chrono::milliseconds next_wait() const;

private:
    void rediscover(Clock::time_point now);
    std::map<std::string, std::string> snapshot() const;

    CatalogWatchDeps deps_;
    std::vector<std::string> files_;
    std::map<std::string, std::string> signatures_;
    Clock::time_point next_discover_{};
    std::optional<Clock::time_point> changed_at_;
    std::mutex mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace excubitor::backend
