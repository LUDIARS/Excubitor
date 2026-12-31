// Domain: secrets
// @spec 13.1 設定ストア
#include "secrets/settings.hpp"

#include "common/json_fields.hpp"
#include "common/private_file.hpp"
#include "daily/daily_scheduler.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/domain_root.hpp"
#include "secrets/encrypted_blob.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <cmath>

namespace excubitor::secrets {
namespace {

constexpr const char* kDiscordEnv = "EXCUBITOR_DISCORD_WEBHOOK_URL";
/** A service gets its runtime config as one environment variable; far less than this fits there. */
constexpr std::size_t kMaxRuntimeConfigBytes = 1u << 20;
constexpr const char* kPackageAuditEnv = "EXCUBITOR_PACKAGE_AUDIT_DISCORD_WEBHOOK_URL";

/** config.settings.<key>, or an empty object. */
Json section(const Json& config, const char* key) {
    const Json* settings = fields::member(config, "settings");
    const Json* found = settings == nullptr ? nullptr : fields::member(*settings, key);
    return found != nullptr && found->is_object() ? *found : Json::object();
}

Json notification(const Json& config, const char* key) {
    const Json notifications = section(config, "notifications");
    const Json* found = fields::member(notifications, key);
    return found != nullptr && found->is_object() ? *found : Json(nullptr);
}

/** The object at config[a], made when it is not one. */
Json& object_at(Json& parent, const char* key) {
    Json& value = parent[key];
    if (!value.is_object()) value = Json::object();
    return value;
}

std::string normalized_webhook(const std::string& url) {
    try {
        return daily::normalize_discord_webhook_url(url);
    } catch (const std::invalid_argument& error) {
        throw SettingsError(error.what());
    }
}

/** clear, a new URL, or the stored one. */
std::string picked_webhook(bool clear, const std::optional<std::string>& next, const Json& stored, const char* key) {
    if (clear) return "";
    if (next && !lapilli::text::js_trim(*next).empty()) return normalized_webhook(*next);
    return fields::text_or_empty(stored, key);
}

std::vector<std::string> split_list(const std::string& text) {
    std::vector<std::string> out;
    for (const auto& item : lapilli::text::js_split(text, ",")) {
        std::string value = lapilli::text::ascii_lower(lapilli::text::js_trim(item));
        if (!value.empty()) out.push_back(std::move(value));
    }
    return out;
}

std::vector<std::string> normalized_hostnames(const std::vector<std::string>& hostnames) {
    std::vector<std::string> out;
    for (const auto& raw : hostnames) {
        std::string host = lapilli::text::ascii_lower(lapilli::text::js_trim(raw));
        if (host.empty()) continue;
        if (host.find("://") != std::string::npos || host.find_first_of("/, \t\r\n\f\v") != std::string::npos) {
            throw SettingsError("allowlist hostname が不正: \"" + raw + "\" (スキーム・パス・空白は含められない)");
        }
        if (std::find(out.begin(), out.end(), host) == out.end()) out.push_back(std::move(host));
    }
    return out;
}

std::string checked_code(const std::string& code) {
    const auto letter = [](char c) { return c >= 'a' && c <= 'z'; };
    const bool ok = !code.empty() && letter(code[0]) &&
                    std::all_of(code.begin(), code.end(), [&letter](char c) { return letter(c) || (c >= '0' && c <= '9') || c == '-'; });
    if (!ok) throw ServiceRuntimeConfigValidationError("service code must contain lowercase letters, digits, and hyphens only");
    return code;
}

Json config_status(const std::optional<Json>& config) {
    std::vector<std::string> keys;
    if (config) {
        for (const auto& item : config->items()) keys.push_back(item.key());
    }
    std::sort(keys.begin(), keys.end(), lapilli::text::JsLess{});
    return Json{{"configured", config.has_value()}, {"keys", keys}};
}

void check_size(const Json& config) {
    if (lapilli::json::stringify(config).size() > kMaxRuntimeConfigBytes) throw ServiceRuntimeConfigValidationError("runtime config must be at most 1 MiB of JSON");
}

/** The stored config of one service. */
std::optional<Json> runtime_config_of(const Json& config, const std::string& code) {
    const Json* configs = fields::member(config, "serviceRuntimeConfigs");
    if (configs == nullptr || !configs->is_object() || !configs->contains(code)) return std::nullopt;
    const Json& value = (*configs)[code];
    if (!value.is_object()) throw ServiceRuntimeConfigValidationError("runtime config must be a JSON object");
    return value;
}

const char* source_name(bool from_env, bool from_config) { return from_env ? "env" : from_config ? "config" : "unset"; }

} // namespace

Settings::Settings(const env::Reader& env, SettingsLog log) : env_(env), log_(std::move(log)) {}

void Settings::log_saved_runtime_config(const std::string& code, const Json& status) const {
    log_(30, "saved encrypted service runtime configuration", Json{{"code", code}, {"configured", status["configured"]}, {"keys", status["keys"]}});
}

std::optional<std::string> Settings::trimmed_env(const char* name) const {
    std::string value = lapilli::text::js_trim(env_.get(name).value_or(""));
    return value.empty() ? std::nullopt : std::optional(std::move(value));
}

const Settings::Loaded& Settings::load() {
    const auto path = lapilli::fs::from_utf8(config_path(env_));
    std::error_code ec;
    std::pair<std::filesystem::file_time_type, std::uintmax_t> seen{};
    seen.second = std::filesystem::file_size(path, ec);
    if (ec) seen.second = 0;
    else seen.first = std::filesystem::last_write_time(path, ec);
    // A key that could not be loaded is tried again.
    if (loaded_ && seen == seen_ && loaded_->state != ConfigState::locked) return *loaded_;
    MasterKeys keys(env_);
    ConfigStore store(env_, keys);
    Loaded loaded{store.value(), store.state()};
    for (const auto& warning : store.warnings()) log_(40, warning, Json::object());
    loaded_ = std::move(loaded);
    seen_ = seen;
    return *loaded_;
}

Json Settings::read() {
    std::lock_guard lock(mutex_);
    return load().value;
}

void Settings::update(const std::function<void(Json& config)>& change) {
    update_if([&change](Json& config) {
        change(config);
        return true;
    });
}

void Settings::update_if(const std::function<bool(Json& config)>& change) {
    std::lock_guard lock(mutex_);
    const FolderLock folder(config_path(env_));
    Json config = load().value;
    if (loaded_->state == ConfigState::locked) throw std::runtime_error("config.enc is not writable: the master key could not be loaded");
    if (change(config)) write(config);
}

void Settings::write(const Json& config) {
    const std::string path = config_path(env_);
    if (loaded_->state == ConfigState::unreadable) {
        // Nothing here can open it, but a person may still have the key.
        const std::string kept = path + ".unreadable";
        std::filesystem::copy_file(lapilli::fs::from_utf8(path), lapilli::fs::from_utf8(kept), std::filesystem::copy_options::overwrite_existing);
        log_(40, "config.enc could not be opened; it is kept beside the new one", Json{{"path", kept}});
    }
    ensure_master_key(env_);
    MasterKeys keys(env_);
    const Json blob = seal_encrypted_blob(config, keys.current());
    if (!open_encrypted_blob(blob, keys.current())) throw std::runtime_error("config.enc could not be sealed");
    const std::string text = lapilli::json::stringify(blob);
    if (text.size() > kMaxConfigBytes) throw SettingsError("the settings would be larger than config.enc may be (16 MiB)");
    replace_private_file(path, text);
    loaded_.reset();
}

void Settings::migrate_legacy() {
    std::lock_guard lock(mutex_);
    if (load().state != ConfigState::legacy) return;
    try {
        const FolderLock folder(config_path(env_));
        write(Json(loaded_->value));
        log_(30, "config.enc re-encrypted with the stored master key", Json::object());
    } catch (const std::exception& error) {
        log_(40, "config.enc re-encryption failed; legacy file kept", Json{{"err", error.what()}});
    }
}

Json Settings::domain_root_status() {
    const auto given = trimmed_env("EXCUBITOR_DOMAIN_ROOT");
    const std::optional<std::string> from_env = given ? std::optional(normalize_domain_root(*given)) : std::nullopt;
    std::optional<std::string> stored = fields::text(read().value("settings", Json::object()), "domainRoot");
    if (stored) {
        try {
            stored = stored->empty() ? std::nullopt : std::optional(normalize_domain_root(*stored));
        } catch (const std::invalid_argument&) {
            stored.reset();
        }
    }
    Json out = Json::object();
    out["value"] = from_env ? *from_env : stored.value_or("");
    out["source"] = source_name(from_env.has_value(), stored.has_value());
    out["configured"] = stored.has_value();
    out["env"] = fields::or_null(from_env);
    out["default_value"] = "";
    out["storePath"] = config_path(env_);
    return out;
}

void Settings::set_domain_root(const std::string& input) {
    const std::string value = normalize_domain_root(input);
    update([&value](Json& config) { object_at(config, "settings")["domainRoot"] = value; });
    log_(30, "saved domain root setting", Json{{"domainRoot", value}});
}

Json Settings::cf_tunnel_status() {
    const auto from_env = split_list(env_.get("EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES").value_or(""));
    const Json stored = fields::list(section(read(), "cfTunnel"), "allowedHostnames");
    Json out = Json::object();
    out["allowed_hostnames"] = from_env.empty() ? stored : Json(from_env);
    out["allowed_hostnames_source"] = source_name(!from_env.empty(), !stored.empty());
    out["stored"] = Json{{"allowed_hostnames", stored}};
    out["direct_env_credentials"] = trimmed_env("EXCUBITOR_CF_API_TOKEN") && trimmed_env("EXCUBITOR_CF_ACCOUNT_ID");
    out["storePath"] = config_path(env_);
    return out;
}

Json Settings::save_cf_tunnel(const std::optional<std::vector<std::string>>& hostnames) {
    const auto next = hostnames ? std::optional(normalized_hostnames(*hostnames)) : std::nullopt;
    update([&next](Json& config) {
        // Only this one is kept: the project settings an old version stored go.
        Json tunnel = Json::object();
        const Json list = next ? Json(*next) : fields::list(section(config, "cfTunnel"), "allowedHostnames");
        if (!list.empty()) tunnel["allowedHostnames"] = list;
        object_at(config, "settings")["cfTunnel"] = std::move(tunnel);
    });
    log_(30, "saved cf-tunnel settings", Json{{"allowlistCount", next ? next->size() : 0}});
    return cf_tunnel_status();
}

Json Settings::discord_status() {
    const auto from_env = trimmed_env(kDiscordEnv);
    const auto config = daily::discord_config(from_env, read());
    Json out = Json::object();
    out["configured"] = config.has_value();
    out["enabled"] = config && config->enabled;
    out["source"] = source_name(from_env.has_value(), config.has_value());
    out["downtime_threshold_sec"] = config ? config->downtime_threshold_sec : 60;
    out["notify_recovery"] = !config || config->notify_recovery;
    out["peer_alerts"] = config && config->peer_alerts;
    out["storePath"] = config_path(env_);
    return out;
}

Json Settings::save_discord(const DiscordInput& input) {
    update([&](Json& config) {
        const Json stored = notification(config, "discord");
        Json next = Json::object();
        next["webhookUrl"] = picked_webhook(input.clear_webhook, input.webhook_url, stored, "webhookUrl");
        if (input.enabled && next["webhookUrl"] == "" && !trimmed_env(kDiscordEnv)) {
            throw SettingsError("Discord webhook URL is required when notifications are enabled");
        }
        next["enabled"] = input.enabled;
        next["downtimeThresholdSec"] = std::clamp(std::floor(input.downtime_threshold_sec), 60.0, 86400.0);
        next["notifyRecovery"] = input.notify_recovery;
        next["peerAlerts"] = input.peer_alerts.value_or(fields::is_true(stored, "peerAlerts"));
        object_at(object_at(config, "settings"), "notifications")["discord"] = std::move(next);
    });
    log_(30, "saved Discord notification settings", Json{{"enabled", input.enabled}});
    return discord_status();
}

std::optional<std::string> Settings::discord_webhook() {
    const auto config = daily::discord_config(trimmed_env(kDiscordEnv), read());
    return config && config->enabled ? std::optional(config->webhook_url) : std::nullopt;
}

Json Settings::package_audit_status() {
    const auto from_env = trimmed_env(kPackageAuditEnv);
    const Json stored = notification(read(), "packageAuditDiscord");
    const std::string url = from_env.value_or(fields::text_or_empty(stored, "webhookUrl"));
    if (!url.empty()) (void)normalized_webhook(url);
    Json out = Json::object();
    out["configured"] = !url.empty();
    out["enabled"] = !url.empty() && fields::boolean(stored, "enabled").value_or(true);
    out["source"] = source_name(from_env.has_value(), !url.empty());
    out["storePath"] = config_path(env_);
    return out;
}

Json Settings::save_package_audit(const WebhookInput& input) {
    update([&](Json& config) {
        Json next = Json::object();
        next["webhookUrl"] = picked_webhook(input.clear_webhook, input.webhook_url, notification(config, "packageAuditDiscord"), "webhookUrl");
        if (input.enabled && next["webhookUrl"] == "" && !trimmed_env(kPackageAuditEnv)) {
            throw SettingsError("Package audit Discord webhook URL is required when notifications are enabled");
        }
        next["enabled"] = input.enabled;
        object_at(object_at(config, "settings"), "notifications")["packageAuditDiscord"] = std::move(next);
    });
    log_(30, "saved package audit Discord notification settings", Json{{"enabled", input.enabled}});
    return package_audit_status();
}

std::optional<std::string> Settings::package_audit_webhook() {
    const Json stored = notification(read(), "packageAuditDiscord");
    const std::string url = trimmed_env(kPackageAuditEnv).value_or(fields::text_or_empty(stored, "webhookUrl"));
    if (url.empty() || !fields::boolean(stored, "enabled").value_or(true)) return std::nullopt;
    return normalized_webhook(url);
}

std::optional<std::pair<std::string, std::string>> Settings::ergo_watch_webhooks() {
    const Json stored = notification(read(), "ergoWatchDiscord");
    const auto url = [&stored](const char* key) {
        const std::string text = fields::text_or_empty(stored, key);
        return text.empty() ? text : normalized_webhook(text);
    };
    if (!fields::is_true(stored, "enabled") || url("webhookUrl").empty()) return std::nullopt;
    return std::pair{url("webhookUrl"), url("privateWebhookUrl")};
}

Json Settings::ergo_watch_status() {
    const Json stored = notification(read(), "ergoWatchDiscord");
    Json out = Json::object();
    out["configured"] = !fields::text_or_empty(stored, "webhookUrl").empty();
    out["private_configured"] = !fields::text_or_empty(stored, "privateWebhookUrl").empty();
    out["enabled"] = fields::is_true(stored, "enabled");
    out["storePath"] = config_path(env_);
    return out;
}

Json Settings::save_ergo_watch(const ErgoWatchInput& input) {
    update([&](Json& config) {
        const Json stored = notification(config, "ergoWatchDiscord");
        Json next = Json::object();
        next["webhookUrl"] = picked_webhook(input.main.clear_webhook, input.main.webhook_url, stored, "webhookUrl");
        next["privateWebhookUrl"] = picked_webhook(input.clear_private_webhook, input.private_webhook_url, stored, "privateWebhookUrl");
        next["enabled"] = input.main.enabled;
        if (input.main.enabled && next["webhookUrl"] == "") {
            throw SettingsError("Ergo watch Discord webhook URL is required when notifications are enabled");
        }
        object_at(object_at(config, "settings"), "notifications")["ergoWatchDiscord"] = std::move(next);
    });
    log_(30, "saved Ergo watch Discord notification settings", Json{{"enabled", input.main.enabled}});
    return ergo_watch_status();
}

std::optional<Json> Settings::runtime_config(const std::string& code) {
    checked_code(code);
    return runtime_config_of(read(), code);
}

std::pair<Json, int> Settings::update_runtime_config(const std::string& code,
                                                     const std::function<std::pair<Json, int>(const std::optional<Json>&)>& change) {
    checked_code(code);
    Json status;
    int count = 0;
    update_if([&](Json& config) {
        const auto current = runtime_config_of(config, code);
        auto [next, changed] = change(current);
        count = changed;
        status = config_status(changed == 0 ? current : std::optional(next));
        if (changed != 0) {
            check_size(next);
            object_at(config, "serviceRuntimeConfigs")[code] = std::move(next);
        }
        return changed != 0;
    });
    if (count != 0) log_saved_runtime_config(code, status);
    return {std::move(status), count};
}

Json Settings::runtime_config_status(const std::string& code) { return config_status(runtime_config(code)); }

Json Settings::save_runtime_config(const std::string& code, const std::optional<Json>& value) {
    checked_code(code);
    if (value && !value->is_object()) throw ServiceRuntimeConfigValidationError("runtime config must be a JSON object");
    if (value) check_size(*value);
    update([&](Json& config) {
        Json& configs = object_at(config, "serviceRuntimeConfigs");
        if (value) configs[code] = *value;
        else configs.erase(code);
    });
    Json status = config_status(value);
    log_saved_runtime_config(code, status);
    return status;
}

std::pair<Json, int> update_runtime_config_elements(const std::optional<Json>& current, const std::string& key, const Json& match,
                                                    const std::optional<Json>& set, bool remove) {
    if (match.empty()) throw SettingsError("match must name at least one field");
    if (remove == set.has_value()) throw SettingsError("specify exactly one of set or remove");
    if (set && set->empty()) throw SettingsError("set must name at least one field");
    if (!current) throw SettingsError("runtime config is not configured");
    const auto list = current->find(key);
    if (list == current->end() || !list->is_array()) throw SettingsError(key + " is not an array");
    int matched = 0;
    Json next = Json::array();
    for (const Json& element : *list) {
        bool hit = element.is_object();
        for (auto wanted = match.begin(); hit && wanted != match.end(); ++wanted) {
            const auto found = element.find(wanted.key());
            hit = found == element.end() ? wanted->is_null() : *found == *wanted;
        }
        if (hit) ++matched;
        if (hit && remove) continue;
        next.push_back(element);
        if (hit) next.back().update(*set);
    }
    Json config = *current;
    if (matched > 0) config[key] = std::move(next);
    return {std::move(config), matched};
}

} // namespace excubitor::secrets
