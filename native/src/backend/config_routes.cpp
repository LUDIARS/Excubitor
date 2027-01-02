// Domain: http-api
#include "backend/config_routes.hpp"

#include "common/body_reader.hpp"
#include "common/json_fields.hpp"

#include <functional>
#include <optional>
#include <stdexcept>
#include <utility>

namespace excubitor::backend {
namespace {

using lapilli::Json;
using secrets::ServiceRuntimeConfigValidationError;
using secrets::Settings;
using secrets::SettingsError;

LocalResponse failed(const char* error, const std::string& message, int status = 400) {
    return json_response(Json{{"error", error}, {"message", message}}, status);
}

LocalResponse invalid_body(const fields::BodyReader& body) {
    return json_response(Json{{"error", "invalid_body"}, {"detail", body.flatten()}}, 400);
}

/** {"ok":true,"<key>":status}; 400 with why the settings were refused, or 500 when they were fine and could not be kept. */
LocalResponse saved(const char* key, const char* error, const std::function<Json()>& save) {
    try {
        Json out = Json::object();
        out["ok"] = true;
        out[key] = save();
        return json_response(out);
    } catch (const SettingsError& refused) {
        return failed(error, refused.what());
    } catch (const std::invalid_argument& refused) {
        return failed(error, refused.what());
    } catch (const std::exception& broken) {
        return failed("config_save_failed", broken.what(), 500);
    }
}

LocalResponse runtime_config_status(Settings& settings, const ApiRequest& request) {
    const std::string code = request.param("code");
    try {
        return json_response(Json{{"code", code}, {"runtime_config", settings.runtime_config_status(code)}});
    } catch (const ServiceRuntimeConfigValidationError& refused) {
        return failed("invalid_service_code", refused.what());
    } catch (const std::exception&) {
        return json_response(Json{{"error", "runtime_config_status_failed"}}, 500);
    }
}

LocalResponse put_runtime_config(Settings& settings, const ApiRequest& request) {
    fields::BodyReader body(request.json_or_empty());
    const auto config = body.nullable_record("config");
    if (!body.ok()) return invalid_body(body);
    const std::string code = request.param("code");
    try {
        return json_response(Json{{"ok", true}, {"code", code}, {"runtime_config", settings.save_runtime_config(code, config.value)}});
    } catch (const ServiceRuntimeConfigValidationError& refused) {
        return failed("invalid_runtime_config", refused.what());
    } catch (const SettingsError& refused) {
        return failed("invalid_runtime_config", refused.what());
    } catch (const std::exception&) {
        return json_response(Json{{"error", "runtime_config_save_failed"}}, 500);
    }
}

LocalResponse patch_runtime_config(Settings& settings, const ApiRequest& request) {
    fields::BodyReader body(request.json_or_empty());
    const auto key = body.text("key", {.min = 1, .max = 128});
    const auto match = body.scalars("match");
    const auto set = body.optional_scalars("set");
    const auto remove = body.optional_boolean("remove");
    body.strict({"key", "match", "set", "remove"});
    if (!body.ok()) return invalid_body(body);
    const std::string code = request.param("code");
    try {
        const auto status = settings.update_runtime_config(code, [&](const std::optional<Json>& current) {
            return secrets::update_runtime_config_elements(current, *key, *match, set, remove.value_or(false));
        });
        return json_response(Json{{"ok", true}, {"code", code}, {"matched", status.second}, {"runtime_config", status.first}});
    } catch (const ServiceRuntimeConfigValidationError& refused) {
        return failed("invalid_runtime_config_update", refused.what());
    } catch (const SettingsError& refused) {
        return failed("invalid_runtime_config_update", refused.what());
    } catch (const std::exception&) {
        return json_response(Json{{"error", "runtime_config_save_failed"}}, 500);
    }
}

LocalResponse put_discord(Settings& settings, const ApiRequest& request) {
    fields::BodyReader body(request.json_or_empty());
    secrets::DiscordInput input;
    input.webhook_url = body.optional_text("webhook_url");
    input.enabled = body.boolean("enabled").value_or(false);
    input.downtime_threshold_sec = body.optional_integer("downtime_threshold_sec", 60, 86400).value_or(60);
    input.notify_recovery = body.optional_boolean("notify_recovery").value_or(true);
    input.peer_alerts = body.optional_boolean("peer_alerts");
    input.clear_webhook = body.optional_boolean("clear_webhook").value_or(false);
    if (!body.ok()) return invalid_body(body);
    return saved("discord", "invalid_discord_webhook", [&] { return settings.save_discord(input); });
}

LocalResponse put_package_audit(Settings& settings, const ApiRequest& request) {
    fields::BodyReader body(request.json_or_empty());
    secrets::WebhookInput input;
    input.webhook_url = body.optional_text("webhook_url");
    input.enabled = body.boolean("enabled").value_or(false);
    input.clear_webhook = body.optional_boolean("clear_webhook").value_or(false);
    if (!body.ok()) return invalid_body(body);
    return saved("discord", "invalid_discord_webhook", [&] { return settings.save_package_audit(input); });
}

LocalResponse put_ergo_watch(Settings& settings, const ApiRequest& request) {
    fields::BodyReader body(request.json_or_empty());
    secrets::ErgoWatchInput input;
    input.main.webhook_url = body.optional_text("webhook_url");
    input.private_webhook_url = body.optional_text("private_webhook_url");
    input.main.enabled = body.boolean("enabled").value_or(false);
    input.main.clear_webhook = body.optional_boolean("clear_webhook").value_or(false);
    input.clear_private_webhook = body.optional_boolean("clear_private_webhook").value_or(false);
    if (!body.ok()) return invalid_body(body);
    return saved("discord", "invalid_discord_webhook", [&] { return settings.save_ergo_watch(input); });
}

/** Sends a line to a webhook that is set and switched on. `name` starts the messages. */
LocalResponse test_webhook(const std::optional<std::string>& url, const std::string& name, const char* content,
                           const std::function<void(const std::string&, const std::string&)>& send) {
    if (!url) return json_response(Json{{"ok", false}, {"error", "notifications_disabled"}, {"message", name + " notifications are not enabled"}}, 400);
    try {
        send(*url, content);
        return json_response(Json{{"ok", true}, {"message", name + " webhook test succeeded"}});
    } catch (const std::exception& error) {
        return json_response(Json{{"ok", false}, {"error", "webhook_test_failed"}, {"message", error.what()}}, 502);
    }
}

} // namespace

void add_config_routes(ApiRouter& router, ConfigRoutesDeps deps) {
    Settings& settings = *deps.settings;
    router.add("GET", "/api/v1/config", [&settings](const ApiRequest&) {
        return json_response(Json{{"domain_root", settings.domain_root_status()}, {"cf_tunnel", settings.cf_tunnel_status()}});
    });
    router.add("GET", "/api/v1/config/domain-root",
               [&settings](const ApiRequest&) { return json_response(Json{{"domain_root", settings.domain_root_status()}}); });
    router.add("PUT", "/api/v1/config/domain-root", [&settings, reload = deps.reload_catalog](const ApiRequest& request) {
        fields::BodyReader body(request.json_or_empty());
        const auto root = body.text("domain_root", {.min = 1});
        if (!body.ok()) return invalid_body(body);
        // The setting is kept even where the catalog cannot be read again: that is told beside it.
        std::optional<std::string> not_reloaded;
        LocalResponse answer = saved("domain_root", "invalid_domain_root", [&] {
            settings.set_domain_root(*root);
            try {
                reload("domain root change");
            } catch (const std::exception& error) {
                not_reloaded = error.what();
            }
            return settings.domain_root_status();
        });
        if (!not_reloaded) return answer;
        Json body_with_warning = lapilli::json::parse(answer.body);
        body_with_warning["warning"] = "catalog_reload_failed";
        body_with_warning["message"] = *not_reloaded;
        return json_response(body_with_warning);
    });
    router.add("GET", "/api/v1/config/notifications", [&settings](const ApiRequest&) {
        return json_response(Json{{"discord", settings.discord_status()},
                                  {"package_audit_discord", settings.package_audit_status()},
                                  {"ergo_watch_discord", settings.ergo_watch_status()}});
    });
    router.add("GET", "/api/v1/config/cf-tunnel",
               [&settings](const ApiRequest&) { return json_response(Json{{"cf_tunnel", settings.cf_tunnel_status()}}); });
    router.add("PUT", "/api/v1/config/cf-tunnel", [&settings](const ApiRequest& request) {
        fields::BodyReader body(request.json_or_empty());
        const auto hostnames = body.optional_texts("allowed_hostnames");
        if (!body.ok()) return invalid_body(body);
        return saved("cf_tunnel", "invalid_cf_tunnel_settings", [&] { return settings.save_cf_tunnel(hostnames); });
    });
    router.add("GET", "/api/v1/config/services/:code/runtime-config",
               [&settings](const ApiRequest& request) { return runtime_config_status(settings, request); });
    router.add("PUT", "/api/v1/config/services/:code/runtime-config",
               [&settings](const ApiRequest& request) { return put_runtime_config(settings, request); });
    router.add("PATCH", "/api/v1/config/services/:code/runtime-config/elements",
               [&settings](const ApiRequest& request) { return patch_runtime_config(settings, request); });
    router.add("PUT", "/api/v1/config/notifications/discord", [&settings](const ApiRequest& request) { return put_discord(settings, request); });
    router.add("PUT", "/api/v1/config/notifications/package-audit/discord",
               [&settings](const ApiRequest& request) { return put_package_audit(settings, request); });
    router.add("PUT", "/api/v1/config/notifications/ergo-watch/discord",
               [&settings](const ApiRequest& request) { return put_ergo_watch(settings, request); });
    router.add("POST", "/api/v1/config/notifications/discord/test", [&settings, send = deps.send_discord](const ApiRequest&) {
        return test_webhook(settings.discord_webhook(), "Discord", "✅ Excubitor Discord webhook test succeeded.", send);
    });
    router.add("POST", "/api/v1/config/notifications/package-audit/discord/test", [&settings, send = deps.send_discord](const ApiRequest&) {
        return test_webhook(settings.package_audit_webhook(), "Package audit Discord", "✅ Excubitor package audit webhook test succeeded.", send);
    });
}

} // namespace excubitor::backend
