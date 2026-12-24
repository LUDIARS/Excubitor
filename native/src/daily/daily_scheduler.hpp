// Domain: update
// DailyUpdateScheduler (src/update/daily/scheduler.ts) and notifyDailyFailure (notify.ts):
//   start(): an interrupted run is recovered first (even when the option is now off; not in safe
//            mode), then a check every 30 s (and one at once).
//   tick:    a run left "running" is recovered; else, when today's slot is due and free, the
//            accepted operations drain, the catalog is read and each repository is updated in
//            turn (Excubitor's own last). A repository that cannot be prepared is skipped; a
//            failure that leaves a checkpoint becomes a failed recovery.
//   a failed recovery turns the automatic update off, records a critical error task
//            ("daily-update:<run id>") and posts to Discord when it is configured.
//   close(): no new check; waits for the one running.
#pragma once
#include "daily/daily_store.hpp"
#include "daily/daily_transaction.hpp"
#include "db/sqlite.hpp"
#include <lapilli/http/client.hpp>
#include <lapilli/json.hpp>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace excubitor::daily {

using lapilli::Json;

/** normalizeDiscordWebhookUrl: https, a Discord host, /api/webhooks/<id>/<token>; no query or fragment. Throws. */
std::string normalize_discord_webhook_url(const std::string& input);

struct DiscordConfig {
    std::string webhook_url;
    bool enabled = true;
    /** 60 .. 86400 */
    long long downtime_threshold_sec = 60;
    bool notify_recovery = true;
    bool peer_alerts = false;
};

/** getDiscordNotificationConfig: EXCUBITOR_DISCORD_WEBHOOK_URL, else settings.notifications.discord. */
std::optional<DiscordConfig> discord_config(const std::optional<std::string>& env_url, const Json& config_store);

/** sendDiscordWebhook: POST {"content", "allowed_mentions"} (2000 UTF-16 units at most), 5 s, no redirect. Throws. */
void send_discord_webhook(const std::string& webhook_url, const std::string& content,
                          const std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>& fetch);

struct DailyNotifyDeps {
    db::Database* database = nullptr;
    std::string hostname;
    std::function<std::optional<DiscordConfig>()> discord;
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
    std::function<long long()> now_ms;
    std::function<void(const std::string& message, const Json& fields)> log_error = [](const std::string&, const Json&) {};
};

/** notifyDailyFailure: the error task, the log line, Discord, then run.notification (saved by the caller). */
void notify_daily_failure(Json& run, const std::string& detail, const DailyNotifyDeps& deps);

struct DailySchedulerOptions {
    DailyStore* store = nullptr;
    /** The Ars root (the repositories are its folders) and Excubitor's own checkout. */
    std::string root;
    std::string self_root;
    DailyRuntime runtime;
    DailyCommand command = daily_command;
    /** drainControls: every accepted local-control operation has finished. */
    std::function<void()> drain_controls;
    std::function<std::chrono::system_clock::time_point()> now = [] { return std::chrono::system_clock::now(); };
    std::function<std::string()> now_iso;
    std::function<std::string()> new_id;
    /** detectSafeMode(). */
    std::function<bool()> safe_mode = [] { return false; };
    /** notifyDailyFailure (the run is saved afterwards). */
    std::function<void(Json& run, const std::string& detail)> notify = [](Json&, const std::string&) {};
    std::function<void(const std::string& message)> log_error = [](const std::string&) {};
    std::chrono::milliseconds interval{30000};
    /** The transaction (tests); built from runtime and command when empty. */
    std::function<std::unique_ptr<DailyTransaction>()> transaction;
};

/** Thread-safety: thread-safe (one tick at a time), except start() and close(), which are the owner's. Reentrancy: DailySchedulerOptions is called with tick_mutex_ held and must not call tick(), start() or close(). */
class DailyScheduler {
public:
    explicit DailyScheduler(DailySchedulerOptions options);
    ~DailyScheduler();
    DailyScheduler(const DailyScheduler&) = delete;
    DailyScheduler& operator=(const DailyScheduler&) = delete;

    void start();
    void close();
    /** One check, on the calling thread (what the timer runs). */
    void tick();

private:
    void loop();
    void recover(Json& run);
    void fail_recovery(Json& run, const std::string& detail);
    void finish(Json& run);

    DailySchedulerOptions options_;
    std::unique_ptr<DailyTransaction> transaction_;
    std::mutex mutex_;
    std::condition_variable changed_;
    bool closing_ = false;
    bool started_ = false;
    std::mutex tick_mutex_;
    std::thread thread_;
};

} // namespace excubitor::daily
