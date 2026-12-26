// Domain: network-watch
#include "netwatch/observation.hpp"

#include <lapilli/js_math.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <regex>
#include <stdexcept>
#include <string_view>

namespace excubitor::netwatch {
namespace {

/** The order of the fields is the order of the columns. */
enum Field : std::size_t {
    kTime, kProtocols, kIpSrc, kIpDst, kIp6Src, kIp6Dst, kTcpDstPort, kUdpSrcPort, kUdpDstPort, kSyn, kAck, kDnsResponse, kDnsName, kDnsA, kDnsAaaa,
    kSni, kHttpHost, kSrcCountry, kDstCountry, kSrcCountry6, kDstCountry6, kTcpSrcPort, kFieldCount,
};
constexpr std::array<const char*, kFieldCount> kFields{
    "frame.time_epoch", "frame.protocols", "ip.src", "ip.dst", "ipv6.src", "ipv6.dst", "tcp.dstport", "udp.srcport", "udp.dstport", "tcp.flags.syn",
    "tcp.flags.ack", "dns.flags.response", "dns.qry.name", "dns.a", "dns.aaaa", "tls.handshake.extensions_server_name", "http.host",
    "ip.geoip.src_country_iso", "ip.geoip.dst_country_iso", "ipv6.geoip.src_country_iso", "ipv6.geoip.dst_country_iso", "tcp.srcport",
};

using Columns = std::array<std::string, kFieldCount>;

std::vector<std::string> list_of(const std::string& value) {
    std::vector<std::string> out;
    for (const auto& part : lapilli::text::split(value, ',')) {
        if (std::string item = lapilli::text::js_trim(part); !item.empty()) out.push_back(std::move(item));
    }
    return out;
}

std::optional<std::string> first_of(const std::string& value) {
    auto items = list_of(value);
    return items.empty() ? std::nullopt : std::optional(std::move(items.front()));
}

std::optional<int> port_of(const std::string& value) {
    const auto text = first_of(value);
    const double number = text ? lapilli::js_math::js_to_number(*text) : 0;
    if (!lapilli::js_math::js_is_integer(number) || number <= 0 || number > 65535) return std::nullopt;
    return static_cast<int>(number);
}

/** normalizeDomain */
std::optional<std::string> domain_of(const std::optional<std::string>& value) {
    static const std::regex kName("^[a-z0-9_-]+(\\.[a-z0-9_-]+)*$");
    std::string name = lapilli::text::ascii_lower(lapilli::text::js_trim(value.value_or("")));
    if (name.ends_with('.')) name.pop_back();
    if (name.empty() || name.size() > 253 || !std::regex_match(name, kName)) return std::nullopt;
    return name;
}

/** normalizeCountry */
std::optional<std::string> country_of(const std::string& v4, const std::string& v6) {
    auto value = first_of(v4);
    if (!value) value = first_of(v6);
    const std::string code = lapilli::text::ascii_upper(value.value_or(""));
    const auto letter = [](char c) { return c >= 'A' && c <= 'Z'; };
    return code.size() == 2 && letter(code[0]) && letter(code[1]) ? std::optional(code) : std::nullopt;
}

bool is_flag(const std::string& value, const char* digit, const char* word) {
    const auto text = first_of(value);
    return text == digit || text == word;
}

std::optional<std::string> kind_of(const Columns& cols) {
    if (is_flag(cols[kDnsResponse], "1", "True")) return "dns";
    if (!cols[kSni].empty()) return (":" + cols[kProtocols] + ":").find(":quic:") != std::string::npos ? "quic" : "tls";
    if (!cols[kHttpHost].empty()) return "http";
    if (is_flag(cols[kSyn], "1", "True") && is_flag(cols[kAck], "0", "False")) return "syn";
    return std::nullopt;
}

/** A DNS answer came to this machine; everything else left it. */
std::optional<LocalEndpoint> local_end(const Columns& cols, bool answer) {
    if (!answer) {
        if (const auto tcp = port_of(cols[kTcpSrcPort])) return LocalEndpoint{"tcp", *tcp};
    }
    const auto udp = port_of(cols[answer ? kUdpDstPort : kUdpSrcPort]);
    return udp ? std::optional(LocalEndpoint{"udp", *udp}) : std::nullopt;
}

std::optional<std::string> server_name_of(const std::string& kind, const Columns& cols) {
    if (kind == "tls" || kind == "quic") return domain_of(first_of(cols[kSni]));
    if (kind != "http") return std::nullopt;
    auto host = first_of(cols[kHttpHost]);
    if (!host) return std::nullopt;
    static const std::regex kPort(":\\d+$");
    return domain_of(std::regex_replace(*host, kPort, ""));
}

} // namespace

std::optional<Observation> parse_tshark_line(const std::string& line) {
    Columns cols;
    const auto parts = lapilli::text::split(line, '\t');
    for (std::size_t i = 0; i < std::min(parts.size(), cols.size()); ++i) cols[i] = lapilli::text::js_trim(parts[i]);
    const auto kind = kind_of(cols);
    const double seconds = cols[kTime].empty() ? std::nan("") : lapilli::js_math::js_to_number(cols[kTime]);
    if (!kind || !std::isfinite(seconds)) return std::nullopt;
    const bool answer = *kind == "dns";
    auto remote = first_of(cols[answer ? kIpSrc : kIpDst]);
    if (!remote) remote = first_of(cols[answer ? kIp6Src : kIp6Dst]);
    if (!remote) return std::nullopt;

    Observation out;
    out.kind = *kind;
    out.at_ms = static_cast<long long>(lapilli::js_math::js_round(seconds * 1000));
    out.remote = *remote;
    out.port = port_of(cols[answer ? kUdpSrcPort : kTcpDstPort]);
    if (!answer && !out.port) out.port = port_of(cols[kUdpDstPort]);
    out.server_name = server_name_of(*kind, cols);
    out.country = answer ? country_of(cols[kSrcCountry], cols[kSrcCountry6]) : country_of(cols[kDstCountry], cols[kDstCountry6]);
    out.local = local_end(cols, answer);
    if (answer) {
        auto addresses = list_of(cols[kDnsA]);
        for (auto& address : list_of(cols[kDnsAaaa])) addresses.push_back(std::move(address));
        const auto name = domain_of(first_of(cols[kDnsName]));
        if (name && !addresses.empty()) out.dns = DnsAnswer{*name, std::move(addresses)};
    }
    return out;
}

/** In the kernel, to spare tshark: new TCP connections, DNS, the first TLS record, QUIC's long header, HTTP requests. */
const char* const kDefaultCaptureFilter =
    "(tcp[tcpflags] & (tcp-syn|tcp-ack) == tcp-syn) or (udp port 53) or (tcp port 443 and tcp[((tcp[12:1] & 0xf0) >> 2):1] = 0x16)"
    " or (udp port 443 and udp[8] & 0xc0 == 0xc0) or (tcp dst port 80)";

std::vector<std::string> tshark_args(const std::string& capture_interface, const std::string& capture_filter, const std::string& name_resolution) {
    if (lapilli::text::js_trim(capture_interface).empty()) throw std::runtime_error("netwatch.interface is required");
    // n and N would have tshark ask a DNS server itself.
    if (name_resolution.find_first_not_of("gdmtv") != std::string::npos) {
        throw std::runtime_error("netwatch.name_resolution must only contain g/d/m/t/v (got \"" + name_resolution + "\")");
    }
    std::vector<std::string> args{
        "-i", capture_interface, "-l", "-f", capture_filter, "-Y",
        "(tcp.flags.syn == 1 && tcp.flags.ack == 0) || tls.handshake.type == 1 || http.request || dns.flags.response == 1",
        "-T", "fields", "-E", "header=n", "-E", "separator=/t", "-E", "quote=n", "-E", "occurrence=a", "-E", "aggregator=,"};
    if (name_resolution.empty()) args.push_back("-n");
    else args.insert(args.end(), {"-N", name_resolution});
    for (const char* field : kFields) args.insert(args.end(), {"-e", field});
    return args;
}

} // namespace excubitor::netwatch
