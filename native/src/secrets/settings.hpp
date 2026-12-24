// Domain: secrets
// The settings Excubitor keeps in config.enc (src/secrets/config-store.ts), read and written: the domain
// root, the Discord webhooks, the Cloudflare Tunnel host names and the runtime config of each service.
// The Node backend reads the same file by its time stamp, so it sees what is written here.
// Webhook URLs and config values are never part of a status or a log line.
#pragma once

#include "common/env.hpp"
#include "secrets/config_store.hpp"

#include <lapilli/json.hpp>

#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::secrets {

/** A refused value; the message is for the person who typed it. */
class SettingsError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

using SettingsLog = std::function<void(int level, const std::string& message, const Json& fields)>;

struct DiscordInput {
    std::optional<std::string> webhook_url;
    bool enabled = false;
    double downtime_threshold_sec = 60;
    bool notify_recovery = true;
    std::optional<bool> peer_alerts;
    bool clear_webhook = false;
};

struct WebhookInput {
    std::optional<std::string> webhook_url;
    bool enabled = false;
    bool clear_webhook = false;
};

struct ErgoWatchInput {
    WebhookInput main;
    std::optional<std::string> private_webhook_url;
    bool clear_private_webhook = false;
};

/**
 * Safe for several threads.
 * Thread-safety: thread-safe. Reentrancy: the change passed to update() runs with the lock held and must not call back.
 */
class Settings {
public:
    Settings(const env::Reader& env, SettingsLog log);

    /** The decrypted document; read again when the file changed. {} when it is missing or cannot be opened. */
    Json read();
    /** Writes a file that only opens with the old key again with the stored one (migrateLegacyConfig). */
    void migrate_legacy();

    /** getDomainRootStatus. Throws std::invalid_argument when EXCUBITOR_DOMAIN_ROOT is no host name suffix. */
    Json domain_root_status();
    /** Throws std::invalid_argument. */
    void set_domain_root(const std::string& input);

    Json cf_tunnel_status();
    /** Unset keeps the list; an empty one removes it. Throws SettingsError. */
    Json save_cf_tunnel(const std::optional<std::vector<std::string>>& hostnames);

    Json discord_status();
    Json save_discord(const DiscordInput& input);
    Json package_audit_status();
    Json save_package_audit(const WebhookInput& input);
    Json ergo_watch_status();
    Json save_ergo_watch(const ErgoWatchInput& input);
    /** The webhook to send to, when one is set and switched on. */
    std::optional<std::string> discord_webhook();
    std::optional<std::string> package_audit_webhook();
    /** The public webhook and the private one ("" when there is none). */
    std::optional<std::pair<std::string, std::string>> ergo_watch_webhooks();

    /** getServiceRuntimeConfig; nullopt when none is stored. Throws ServiceRuntimeConfigValidationError. */
    std::optional<Json> runtime_config(const std::string& code);
    /** {configured, keys} */
    Json runtime_config_status(const std::string& code);
    /** nullopt removes it. Throws ServiceRuntimeConfigValidationError. */
    Json save_runtime_config(const std::string& code, const std::optional<Json>& value);
    /**
     * Stores what `change` makes of the config, unless its count is 0; {status, count}. No other write comes in
     * between. Throws ServiceRuntimeConfigValidationError and what `change` throws.
     */
    std::pair<Json, int> update_runtime_config(const std::string& code,
                                               const std::function<std::pair<Json, int>(const std::optional<Json>& current)>& change);

private:
    struct Loaded {
        Json value = Json::object();
        ConfigState state = ConfigState::missing;
    };
    /** With mutex_ held. */
    const Loaded& load();
    void update(const std::function<void(Json& config)>& change);
    /** For a change that may leave the file as it is: false writes nothing. */
    void update_if(const std::function<bool(Json& config)>& change);
    void write(const Json& config);
    void log_saved_runtime_config(const std::string& code, const Json& status) const;
    std::optional<std::string> trimmed_env(const char* name) const;

    const env::Reader& env_;
    SettingsLog log_;
    std::mutex mutex_;
    std::optional<Loaded> loaded_;
    std::pair<std::filesystem::file_time_type, std::uintmax_t> seen_{};
};

/** updateRuntimeConfigElements: `{key, match, set?, remove?}` applied to the stored config; {config, matched}. Throws SettingsError. */
std::pair<Json, int> update_runtime_config_elements(const std::optional<Json>& current, const std::string& key, const Json& match,
                                                    const std::optional<Json>& set, bool remove);

} // namespace excubitor::secrets
