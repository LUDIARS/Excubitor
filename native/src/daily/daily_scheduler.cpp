// Domain: update
#include <lapilli/url.hpp>
#include "daily/daily_scheduler.hpp"

#include "daily/daily_repositories.hpp"

#include <algorithm>
#include <cmath>
#include <regex>
#include <stdexcept>

namespace excubitor::daily {
namespace {

std::string lower(std::string text) {
    for (auto& c : text) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return text;
}

std::string trim(const std::string& text) {
    const char* space = " \t\r\n\v\f";
    const auto begin = text.find_first_not_of(space);
    if (begin == std::string::npos) return {};
    return text.substr(begin, text.find_last_not_of(space) - begin + 1);
}

/** String#slice(0, limit) in UTF-16 units, never splitting a character. */
std::string utf16_prefix(const std::string& text, std::size_t limit) {
    std::size_t units = 0;
    std::size_t i = 0;
    while (i < text.size()) {
        const auto byte = static_cast<unsigned char>(text[i]);
        const std::size_t length = byte < 0x80 ? 1 : byte < 0xE0 ? 2 : byte < 0xF0 ? 3 : 4;
        const std::size_t cost = length == 4 ? 2 : 1;
        if (units + cost > limit) break;
        units += cost;
        i += length;
    }
    return text.substr(0, std::min(i, text.size()));
}

std::string message_of(const std::exception_ptr& error, const char* fallback) {
    try {
        std::rethrow_exception(error);
    } catch (const std::exception& e) {
        return e.what();
    } catch (...) {
        return fallback;
    }
}

} // namespace

std::string normalize_discord_webhook_url(const std::string& input) {
    const std::string url = trim(input);
    const std::string scheme = lower(url.substr(0, std::min<std::size_t>(url.size(), 8)));
    if (scheme != "https://") throw std::invalid_argument("Discord webhook must use HTTPS");
    const std::string rest = url.substr(8);
    const auto path_at = rest.find_first_of("/?#");
    std::string authority = rest.substr(0, path_at);
    if (authority.find('@') != std::string::npos) throw std::invalid_argument("Discord webhook host is not allowed");
    std::string host = authority;
    std::string port;
    if (const auto colon = authority.find(':'); colon != std::string::npos) {
        host = authority.substr(0, colon);
        port = authority.substr(colon);
        if (port == ":"+lapilli::url::default_port("https:")) port.clear();  // the URL serializer drops the default port
    }
    host = lower(host);
    static const char* const kHosts[] = {"discord.com", "canary.discord.com", "ptb.discord.com", "discordapp.com"};
    if (std::find(std::begin(kHosts), std::end(kHosts), host) == std::end(kHosts)) {
        throw std::invalid_argument("Discord webhook host is not allowed");
    }
    std::string path = path_at == std::string::npos ? "/" : rest.substr(path_at);
    path = path.substr(0, path.find_first_of("?#"));
    if (path.empty()) path = "/";
    static const std::regex kPath(R"(^/api/webhooks/\d+/[A-Za-z0-9._-]+$)");
    if (!std::regex_match(path, kPath)) throw std::invalid_argument("Discord webhook path is invalid");
    return "https://" + host + port + path;
}

std::optional<DiscordConfig> discord_config(const std::optional<std::string>& env_url, const Json& config_store) {
    Json stored = nullptr;
    if (config_store.is_object()) {
        const auto settings = config_store.find("settings");
        if (settings != config_store.end() && settings->is_object()) {
            const auto notifications = settings->find("notifications");
            if (notifications != settings->end() && notifications->is_object()) {
                const auto discord = notifications->find("discord");
                if (discord != notifications->end() && discord->is_object()) stored = *discord;
            }
        }
    }
    std::string url;
    const std::string env = env_url ? trim(*env_url) : std::string();
    if (!env.empty()) {
        url = normalize_discord_webhook_url(env);
    } else if (stored.is_object() && stored.contains("webhookUrl") && stored["webhookUrl"].is_string()) {
        url = stored["webhookUrl"].get<std::string>();
    }
    if (url.empty()) return std::nullopt;
    DiscordConfig config;
    config.webhook_url = normalize_discord_webhook_url(url);
    if (stored.is_object() && stored.contains("enabled") && stored["enabled"].is_boolean()) config.enabled = stored["enabled"].get<bool>();
    if (stored.is_object()) {
        if (stored.contains("downtimeThresholdSec") && stored["downtimeThresholdSec"].is_number()) {
            config.downtime_threshold_sec =
                static_cast<long long>(std::max(60.0, std::min(86400.0, std::floor(stored["downtimeThresholdSec"].get<double>()))));
        }
        if (stored.contains("notifyRecovery") && stored["notifyRecovery"].is_boolean()) config.notify_recovery = stored["notifyRecovery"].get<bool>();
        if (stored.contains("peerAlerts") && stored["peerAlerts"].is_boolean()) config.peer_alerts = stored["peerAlerts"].get<bool>();
    }
    return config;
}

void send_discord_webhook(const std::string& webhook_url, const std::string& content,
                          const std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>& fetch) {
    const std::string url = normalize_discord_webhook_url(webhook_url);
    const std::string message = utf16_prefix(trim(content), 2000);
    if (message.empty()) throw std::invalid_argument("Discord notification content is empty");
    Json body = Json::object();
    body["content"] = message;
    body["allowed_mentions"] = Json{{"parse", Json::array()}};
    lapilli::http::ClientRequest request;
    request.method = "POST";
    request.url = url;
    request.redirect = lapilli::http::RedirectMode::error;
    request.headers.emplace_back("content-type", "application/json");
    request.body = lapilli::json::stringify(body);
    request.timeout = std::chrono::milliseconds(5000);
    request.connect_timeout = std::chrono::milliseconds(5000);
    const auto response = fetch(request);
    if (!response.ok()) throw std::runtime_error("Discord webhook failed with HTTP " + std::to_string(response.status));
}

void notify_daily_failure(Json& run, const std::string& detail, const DailyNotifyDeps& deps) {
    const std::string summary = "[" + deps.hostname + "] Daily update recovery failed; automatic updates disabled";
    const long long now = deps.now_ms();
    const std::string id = run.value("id", std::string());
    if (deps.database != nullptr) {
        deps.database->run(
            "INSERT OR IGNORE INTO error_tasks(id,severity,summary,log_excerpt,first_seen_at,last_seen_at,state) "
            "VALUES(?,?,?,?,?,?,'open')",
            {"daily-update:" + id, std::string("critical"), summary, detail, static_cast<std::int64_t>(now), static_cast<std::int64_t>(now)});
    }
    deps.log_error(summary, Json{{"run_id", id}, {"detail", detail}});
    const auto config = deps.discord ? deps.discord() : std::nullopt;
    if (!config || !config->enabled) {
        run["notification"] = "Error recorded in Errors; Discord notifications are not configured/enabled";
        return;
    }
    try {
        send_discord_webhook(config->webhook_url, summary + "\n" + detail + "\nRun: " + id, deps.fetch);
        run["notification"] = "Discord delivered";
    } catch (const std::exception&) {
        run["notification"] = "Error recorded in Errors; Discord delivery failed";
        deps.log_error("daily update notification delivery failed", Json{{"run_id", id}});
    }
}

DailyScheduler::DailyScheduler(DailySchedulerOptions options) : options_(std::move(options)) {
    if (options_.transaction) {
        transaction_ = options_.transaction();
    } else {
        DailyTransactionDeps deps;
        deps.runtime = options_.runtime;
        deps.command = options_.command;
        DailyStore* store = options_.store;
        deps.save = [store](const Json& run) { store->save_run(run); };
        transaction_ = std::make_unique<DailyTransaction>(deps);
    }
}

DailyScheduler::~DailyScheduler() { close(); }

void DailyScheduler::start() {
    {
        std::lock_guard lock(mutex_);
        if (started_ || closing_) return;
        started_ = true;
    }
    // Recovery is mandatory even when the option was turned off during the interrupted run.
    if (auto interrupted = options_.store->active_run(); interrupted && !options_.safe_mode()) {
        std::lock_guard tick(tick_mutex_);
        recover(*interrupted);
    }
    std::lock_guard lock(mutex_);
    if (closing_) return;
    thread_ = std::thread([this] { loop(); });
}

void DailyScheduler::close() {
    {
        std::lock_guard lock(mutex_);
        closing_ = true;
    }
    changed_.notify_all();
    if (thread_.joinable()) thread_.join();
    std::lock_guard tick(tick_mutex_);  // a check started elsewhere has ended
}

void DailyScheduler::loop() {
    while (true) {
        {
            std::lock_guard lock(mutex_);
            if (closing_) return;
        }
        if (!options_.safe_mode()) {
            try {
                tick();
            } catch (const std::exception& error) {
                options_.log_error(std::string("daily update scheduler failed: ") + error.what());
            }
        }
        std::unique_lock lock(mutex_);
        changed_.wait_for(lock, options_.interval, [this] { return closing_; });
        if (closing_) return;
    }
}

void DailyScheduler::tick() {
    std::lock_guard tick(tick_mutex_);
    if (auto pending = options_.store->active_run()) {
        recover(*pending);
        return;
    }
    const auto day = due_daily_date(options_.store->read_settings(), options_.now());
    if (!day) return;
    auto begun = options_.store->begin_run(*day, options_.new_id(), options_.now_iso());
    if (!begun) return;
    Json run = std::move(*begun);
    const auto closing = [this] {
        std::lock_guard lock(mutex_);
        return closing_;
    };
    try {
        options_.drain_controls();
        const Json catalog = options_.runtime.catalog();
        const auto repositories =
            daily_repositories(options_.root, catalog.contains("services") ? catalog["services"] : Json::array(), options_.self_root);
        for (const auto& repository : repositories) {
            if (closing()) break;
            try {
                transaction_->update(repository, run);
            } catch (...) {
                const std::string detail = message_of(std::current_exception(), "Update failed");
                if (run["checkpoint"].is_object()) {
                    fail_recovery(run, detail);
                    return;
                }
                add_daily_event(run, repository.path, "skipped", detail);
                options_.store->save_run(run);
            }
        }
        if (closing()) add_daily_event(run, "", "interrupted", "Supervisor is stopping; remaining repositories not updated");
        finish(run);
    } catch (...) {
        add_daily_event(run, "", "failed", message_of(std::current_exception(), "Daily update failed"));
        if (run["checkpoint"].is_object()) {
            recover(run);
        } else {
            finish(run);
        }
    }
}

void DailyScheduler::recover(Json& run) {
    try {
        options_.drain_controls();
        transaction_->rollback(run);
        add_daily_event(run, "", "interrupted", "Interrupted daily run recovered; remaining repositories not updated");
        finish(run);
    } catch (...) {
        fail_recovery(run, message_of(std::current_exception(), "Recovery failed"));
    }
}

void DailyScheduler::fail_recovery(Json& run, const std::string& detail) {
    auto settings = options_.store->read_settings();
    settings.enabled = false;
    options_.store->save_settings(settings);
    const std::string repository =
        run["checkpoint"].is_object() ? run["checkpoint"].value("path", std::string()) : std::string();
    add_daily_event(run, repository, "recovery-failed", detail);
    run["status"] = "failed";
    run["finishedAt"] = options_.now_iso();
    options_.store->save_run(run);
    options_.notify(run, detail);
    options_.store->save_run(run);
}

void DailyScheduler::finish(Json& run) {
    bool failed = false;
    for (const auto& event : run["events"]) {
        const auto status = event.value("status", std::string());
        if (status != "updated" && status != "unchanged") failed = true;
    }
    run["status"] = failed ? "failed" : "succeeded";
    run["finishedAt"] = options_.now_iso();
    options_.store->save_run(run);
}

} // namespace excubitor::daily
