// Domain: network-watch
// IP addresses as text and as ranges (src/netwatch/address-scope.ts, cidr.ts, isIP of node:net).
#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace excubitor::netwatch {

/** The bytes of an address, first byte first; IPv4 uses the first four. */
using AddressBytes = std::array<std::uint8_t, 16>;

/** isIP: 4, 6 or 0. An IPv6 address may carry a zone ("fe80::1%eth0"). */
int ip_family(std::string_view text);
/** The bytes of an address without a zone. */
std::optional<AddressBytes> parse_ipv4(std::string_view text);
std::optional<AddressBytes> parse_ipv6(std::string_view text);
/** The shortest usual spelling: lower case, the longest run of two or more zero groups as "::". */
std::string format_ipv6(const AddressBytes& bytes);

enum class Scope { public_net, private_net, loopback, link_local, multicast, unspecified };
const char* scope_name(Scope scope);
/** addressScope: nullopt for what is no address. 100.64.0.0/10 (Tailscale) counts as private. */
std::optional<Scope> address_scope(const std::string& address);

struct CidrRange {
    int family = 4;
    AddressBytes first{};
    AddressBytes last{};
    int prefix = 0;
    /** "203.0.113.0/24"; one address has its full prefix. */
    std::string text;
};
/** parseCidr: "address" or "address/prefix"; an address inside a range means the range. */
std::optional<CidrRange> parse_cidr(std::string_view input);
bool overlaps(const CidrRange& a, const CidrRange& b);

} // namespace excubitor::netwatch
