// Domain: federation
// Where the other nodes reach this one (src/federation/listen-config.ts, source-guard.ts):
//   EXCUBITOR_FEDERATION_LISTEN       "host", "host:port" or "[v6]:port", comma separated; unset, nothing listens.
//                                     Every interface at once (0.0.0.0, ::) is refused.
//   EXCUBITOR_FEDERATION_ALLOW_CIDRS  who may connect; else the ranges of Tailscale and Cloudflare Mesh and this machine
#pragma once

#include "common/env.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace excubitor::federation {

struct ListenAddress {
    std::string host;
    std::uint16_t port = 0;

    [[nodiscard]] std::string key() const { return host + ":" + std::to_string(port); }
};

class SourceGuard {
public:
    /** parseCidr: "a.b.c.d/n", "v6/n" or one address. The reason when it is neither. */
    std::optional<std::string> allow(const std::string& cidr);
    [[nodiscard]] bool allows(const std::string& address) const;
    [[nodiscard]] bool empty() const { return ranges_.empty(); }

private:
    struct Range {
        bool v4 = true;
        std::vector<unsigned char> network;
        int prefix = 0;
    };
    std::vector<Range> ranges_;
};

struct ListenConfig {
    /** Nothing listens without addresses; `error` says so when that is a mistake. */
    std::vector<ListenAddress> addresses;
    SourceGuard guard;
    std::optional<std::string> error;
};
/** parseFederationListenConfig */
ListenConfig read_listen_config(const env::Reader& env, std::optional<int> default_port);

/** parseListenEntry: the address, or why it is none. */
std::variant<ListenAddress, std::string> parse_listen_entry(const std::string& entry, std::optional<int> default_port);

/** normalizeAddress: without its zone, and an IPv4 address written as IPv6 as IPv4. */
std::string normalize_address(const std::string& address);

} // namespace excubitor::federation
