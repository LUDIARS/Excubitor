// Domain: network-watch
// @spec Network watch (通信監視)
// What this node watches (src/netwatch/settings.ts): the shared `netwatch` part of the catalog and two variables of this
// machine. No reason to capture is told as such; no other interface or tshark is looked for.
#pragma once

#include "common/env.hpp"
#include "netwatch/destinations.hpp"

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace excubitor::netwatch {

struct CaptureSettings {
    std::string executable;
    std::vector<std::string> args;
    std::string home_country;
    std::size_t max_destinations = 0;
    long long dns_ttl_ms = 0;
    /** 0: tshark is never started anew. */
    long long restart_after_ms = 0;
    long long retry_after_ms = 0;

    /** Whether tshark can go on as it is. */
    [[nodiscard]] bool same_command(const CaptureSettings& other) const { return executable == other.executable && args == other.args; }
};

struct OverlaySettings {
    /** Absolute; empty: no list is written. */
    std::string file;
    std::size_t max_rows = 0;
    /** Every public address, not only the suspicious and foreign ones. */
    bool include_public = true;
    long long interval_ms = 0;
};

struct Settings {
    std::optional<CaptureSettings> capture;
    /** Why there is no capture. */
    std::string disabled_reason;
    OverlaySettings overlay;
    /** 0: no owner is looked for. */
    long long owner_poll_ms = 0;
    SuspicionPolicy policy;
};

/** Throws std::runtime_error when the capture command cannot be built. */
Settings resolve_settings(const lapilli::Json& catalog, const env::Reader& env, const std::string& cwd);

} // namespace excubitor::netwatch
