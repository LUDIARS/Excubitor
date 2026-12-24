// Domain: dns-filter
// @spec DNS filter (DNS フィルタ)
// The DNS filter's settings (src/dnsfilter/settings.ts, endpoint.ts, client-policy.ts): the shared `dns_filter` part of the
// catalog, and where this machine listens and asks. Without both variables it does not listen; no upstream is guessed.
#pragma once

#include "common/env.hpp"
#include "dnsfilter/rules.hpp"
#include "netwatch/address.hpp"

#include <lapilli/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace excubitor::dnsfilter {

struct Endpoint {
    std::string host;
    int port = 53;
    int family = 4;
    bool operator==(const Endpoint& other) const { return host == other.host && port == other.port; }
    /** "127.0.0.1:53", "[::1]:53" */
    [[nodiscard]] std::string text() const;
};
/** parseEndpoint: an address with an optional port, never a name (looking one up would come back here). Throws std::runtime_error. */
Endpoint read_endpoint(const std::string& text);

/** Whose questions are answered: loopback, the LAN, Tailscale and link-local, and what the configuration adds. */
class Clients {
public:
    /** Throws std::runtime_error for a range that cannot be read. */
    explicit Clients(const std::vector<std::string>& extra = {});
    [[nodiscard]] bool allow(const std::string& address) const;

private:
    std::vector<netwatch::CidrRange> ranges_;
};

struct RuleSettings {
    std::string file;
    std::size_t most = 0;
    long long max_ttl_ms = 0;
    DomainSet allowed;
    DomainSet blocked;
    DomainSet doh;
};

struct ServerSettings {
    std::vector<Endpoint> listen;
    Endpoint upstream;
    int upstream_timeout_ms = 0;
    int most_in_flight = 0;
    std::size_t query_log_size = 0;
    std::vector<std::string> extra_clients;
    /** Whether the sockets can stay as they are. */
    [[nodiscard]] bool same_server(const ServerSettings& other) const;
};

struct Settings {
    /** Unset when the filter is off. */
    std::optional<RuleSettings> rules;
    /** Unset when this machine does not listen. */
    std::optional<ServerSettings> server;
    /** Why one of them is unset. */
    std::string disabled_reason;
};
/** Throws std::runtime_error for values that cannot be used. */
Settings resolve_settings(const lapilli::Json& catalog, const env::Reader& env, const std::string& cwd);

} // namespace excubitor::dnsfilter
