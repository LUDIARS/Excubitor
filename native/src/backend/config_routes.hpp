// Domain: http-api
// The settings routes (src/secrets/router.ts), /api/v1/config*: the domain root, the Discord webhooks,
// the Cloudflare Tunnel host names and the runtime config of each service, kept in config.enc.
// Webhook URLs and config values go in and never come out.
#pragma once

#include "backend/api_router.hpp"
#include "secrets/settings.hpp"

#include <functional>
#include <string>

namespace excubitor::backend {

struct ConfigRoutesDeps {
    secrets::Settings* settings = nullptr;
    /** Reads the catalog again: its addresses are built from the domain root. Throws when it cannot be read. */
    std::function<void(const std::string& reason)> reload_catalog;
    /** sendDiscordWebhook; throws with a message for the person. */
    std::function<void(const std::string& url, const std::string& content)> send_discord;
};

void add_config_routes(ApiRouter& router, ConfigRoutesDeps deps);

} // namespace excubitor::backend
