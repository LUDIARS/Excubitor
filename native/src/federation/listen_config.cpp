// Domain: federation
#include "federation/listen_config.hpp"
#include "common/number_text.hpp"

#include <lapilli/text.hpp>

#include <boost/asio/ip/address.hpp>

#include <algorithm>
#include <set>

namespace excubitor::federation {
namespace {

namespace ip = boost::asio::ip;

constexpr const char* kListenEnv = "EXCUBITOR_FEDERATION_LISTEN";
constexpr const char* kAllowEnv = "EXCUBITOR_FEDERATION_ALLOW_CIDRS";
constexpr const char* kDefaultAllow = "100.64.0.0/10, fd7a:115c:a1e0::/48, 127.0.0.0/8, ::1/128";

std::optional<ip::address> address_of(const std::string& text) {
    if (text.empty() || text.find('%') != std::string::npos) return std::nullopt;
    boost::system::error_code ec;
    const auto address = ip::make_address(text, ec);
    return ec ? std::nullopt : std::optional(address);
}

std::vector<unsigned char> bytes_of(const ip::address& address) {
    if (address.is_v4()) {
        const auto raw = address.to_v4().to_bytes();
        return {raw.begin(), raw.end()};
    }
    const auto raw = address.to_v6().to_bytes();
    return {raw.begin(), raw.end()};
}

std::vector<std::string> split_list(const std::string& raw) {
    std::vector<std::string> out;
    for (const auto& part : lapilli::text::js_split(raw, ",")) {
        if (std::string entry = lapilli::text::js_trim(part); !entry.empty()) out.push_back(std::move(entry));
    }
    return out;
}

/** A number of plain digits, at most `max`; nullopt otherwise. */
std::optional<int> small_number(const std::string& text, int max) {
    if (text.empty() || text.size() > 6 || !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; })) return std::nullopt;
    const int value = require_integer<int>(text);
    return value <= max ? std::optional(value) : std::nullopt;
}

} // namespace

std::optional<std::string> SourceGuard::allow(const std::string& cidr) {
    const auto slash = cidr.find('/');
    const auto address = address_of(cidr.substr(0, slash));
    if (!address) return "invalid address \"" + cidr + "\"";
    const int max = address->is_v4() ? 32 : 128;
    const auto prefix = slash == std::string::npos ? std::optional(max) : small_number(cidr.substr(slash + 1), max);
    if (!prefix) return "invalid prefix in \"" + cidr + "\"";
    ranges_.push_back({address->is_v4(), bytes_of(*address), *prefix});
    return std::nullopt;
}

bool SourceGuard::allows(const std::string& given) const {
    const auto address = address_of(normalize_address(given));
    if (!address) return false;
    const auto bytes = bytes_of(*address);
    return std::any_of(ranges_.begin(), ranges_.end(), [&](const Range& range) {
        if (range.v4 != address->is_v4()) return false;
        for (int bit = 0; bit < range.prefix; ++bit) {
            const int mask = 0x80 >> (bit % 8);
            const auto at = static_cast<std::size_t>(bit / 8);
            if (((bytes[at] ^ range.network[at]) & mask) != 0) return false;
        }
        return true;
    });
}

std::string normalize_address(const std::string& address) {
    const std::string plain = address.substr(0, address.find('%'));
    const auto parsed = address_of(plain);
    if (!parsed || !parsed->is_v6() || !parsed->to_v6().is_v4_mapped()) return plain;
    return ip::make_address_v4(ip::v4_mapped, parsed->to_v6()).to_string();
}

std::variant<ListenAddress, std::string> parse_listen_entry(const std::string& entry, std::optional<int> default_port) {
    static const std::set<std::string> kWildcards{"0.0.0.0", "::", "*", "0:0:0:0:0:0:0:0"};
    std::string host = entry;
    std::optional<std::string> port_text;
    const auto close = entry.find(']');
    if (entry.starts_with('[') && close != std::string::npos && close > 1 && (close + 1 == entry.size() || entry[close + 1] == ':')) {
        host = entry.substr(1, close - 1);
        if (close + 1 < entry.size()) port_text = entry.substr(close + 2);
    } else if (const auto address = address_of(entry); !address || address->is_v4()) {
        if (const auto colon = entry.rfind(':'); colon != std::string::npos) {
            host = entry.substr(0, colon);
            port_text = entry.substr(colon + 1);
        }
    }
    if (host.empty()) return "empty host in \"" + entry + "\"";
    const auto address = address_of(host);
    if (kWildcards.contains(host) || (address && address->is_unspecified())) {
        return "refusing wildcard bind \"" + host + "\" (bind the Tailscale / Cloudflare Mesh address of this node instead)";
    }
    // A name is never looked up: what it means could change under the running node.
    if (!address) return "not an address: \"" + host + "\"";
    if (!port_text && !default_port) return "no port for \"" + entry + "\" and the excubitor catalog entry declares no federation port";
    const auto port = port_text ? small_number(*port_text, 65535) : default_port;
    if (!port || *port < 1 || *port > 65535) return "invalid port in \"" + entry + "\"";
    return ListenAddress{host, static_cast<std::uint16_t>(*port)};
}

ListenConfig read_listen_config(const env::Reader& env, std::optional<int> default_port) {
    ListenConfig config;
    const std::string raw = lapilli::text::js_trim(env.get(kListenEnv).value_or(""));
    if (raw.empty()) return config;
    const auto failed = [](const char* name, const std::string& reason) {
        ListenConfig out;
        out.error = std::string(name) + ": " + reason;
        return out;
    };
    for (const auto& entry : split_list(raw)) {
        auto parsed = parse_listen_entry(entry, default_port);
        if (const auto* reason = std::get_if<std::string>(&parsed)) return failed(kListenEnv, *reason);
        config.addresses.push_back(std::get<ListenAddress>(parsed));
    }
    if (config.addresses.empty()) return failed(kListenEnv, "no address given");
    const std::string given = lapilli::text::js_trim(env.get(kAllowEnv).value_or(""));
    for (const auto& entry : split_list(given.empty() ? kDefaultAllow : given)) {
        if (const auto reason = config.guard.allow(entry)) return failed(kAllowEnv, *reason);
    }
    if (config.guard.empty()) return failed(kAllowEnv, "empty allowlist");
    return config;
}

} // namespace excubitor::federation
