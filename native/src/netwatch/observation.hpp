// Domain: network-watch
// What one packet says about where this machine talks to (src/netwatch/types.ts, tshark-command.ts,
// tshark-line.ts). tshark prints one line a packet, only the fields named here; never the payload.
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace excubitor::netwatch {

/** "This name has these addresses." */
struct DnsAnswer {
    std::string name;
    std::vector<std::string> addresses;
};

/** This machine's end of a connection; the OS table tells its process. */
struct LocalEndpoint {
    /** tcp or udp */
    std::string transport;
    int port = 0;
};

struct Observation {
    /** dns, tls, quic, http or syn */
    std::string kind;
    long long at_ms = 0;
    /** The other side; of a DNS answer the DNS server. */
    std::string remote;
    std::optional<int> port;
    /** From the TLS or QUIC handshake or the HTTP Host. */
    std::optional<std::string> server_name;
    std::optional<DnsAnswer> dns;
    /** ISO 3166-1 alpha-2, when Wireshark knows it. */
    std::optional<std::string> country;
    std::optional<LocalEndpoint> local;
};

/** parseTsharkLine: nullopt for a line without a kind, a time and an address. */
std::optional<Observation> parse_tshark_line(const std::string& line);

/** buildTsharkArgs. Throws std::runtime_error for an empty interface or a name resolution that would ask a DNS server. */
std::vector<std::string> tshark_args(const std::string& capture_interface, const std::string& capture_filter, const std::string& name_resolution);
extern const char* const kDefaultCaptureFilter;

} // namespace excubitor::netwatch
