// Domain: startup-preflight
// The adopted public routes against the live Cloudflare Tunnel rules, before a restart depends on
// them (spec/feature/intrusion-origin-adoption.md). GET only, one per tunnel, no retry, and only when
// asked for. "The rule is not there" and "it could not be read" never look alike.
// @spec spec/feature/startup-preflight.md
#pragma once

#include "common/env.hpp"
#include "preflight/report.hpp"

#include <lapilli/http/client.hpp>

#include <chrono>
#include <functional>
#include <optional>
#include <string>

namespace excubitor::preflight {

/** The time every outside read of one preflight shares. */
inline constexpr std::chrono::milliseconds kExternalBudget{8000};

struct OriginSources {
    const env::Reader& env;
    /** The Excubitor checkout. */
    const std::string& root_dir;
    /** The catalog's services; null when it could not be read (self.catalog says why). */
    const Json* services;
    /** config.enc's `settings`. */
    const Json& settings;
    /** A value of the shared Vault: nullopt when it is not registered; throws when it cannot be opened. */
    std::function<std::optional<std::string>(const std::string& name)> secret;
    /** Ask Cloudflare. False leaves the live checks `unknown`. */
    bool external = false;
    /** lapilli::http::fetch; tests substitute their own. */
    std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)> fetch;
};

/** origin.*; nothing when the intrusion monitor is not configured. */
void check_origins(const OriginSources& sources, Checks& out);

/** publicRuleHash(rule, config) of src/intrusion/origin-adoption.ts. */
std::string public_rule_hash(const Json& rule, const Json& tunnel_config);

} // namespace excubitor::preflight
