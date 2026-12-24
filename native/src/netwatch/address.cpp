// Domain: network-watch
// @spec Network watch (通信監視)
#include "netwatch/address.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <vector>

namespace excubitor::netwatch {
namespace {

std::optional<int> small_number(std::string_view text, int most, std::size_t digits) {
    if (text.empty() || text.size() > digits) return std::nullopt;
    int value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + (c - '0');
    }
    return value <= most ? std::optional(value) : std::nullopt;
}

std::optional<unsigned> hex_group(std::string_view text) {
    if (text.empty() || text.size() > 4) return std::nullopt;
    unsigned value = 0;
    for (const char c : text) {
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (digit < 0) return std::nullopt;
        value = value * 16 + static_cast<unsigned>(digit);
    }
    return value;
}

/** One side of "::" (or the whole text): its groups, an IPv4 address at the end counting as two. */
std::optional<std::vector<unsigned>> groups_of(std::string_view text, bool may_embed) {
    std::vector<unsigned> groups;
    if (text.empty()) return groups;
    const auto parts = lapilli::text::split(text, ':');
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (may_embed && i + 1 == parts.size() && parts[i].find('.') != std::string::npos) {
            const auto v4 = parse_ipv4(parts[i]);
            if (!v4) return std::nullopt;
            groups.push_back(static_cast<unsigned>((*v4)[0] << 8 | (*v4)[1]));
            groups.push_back(static_cast<unsigned>((*v4)[2] << 8 | (*v4)[3]));
            continue;
        }
        const auto group = hex_group(parts[i]);
        if (!group) return std::nullopt;
        groups.push_back(*group);
    }
    return groups;
}

bool is_zone(std::string_view text) {
    return !text.empty() && std::all_of(text.begin(), text.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '.' || c == ':';
    });
}

Scope ipv4_scope(const AddressBytes& bytes) {
    const int a = bytes[0];
    const int b = bytes[1];
    if (a == 0) return Scope::unspecified;
    if (a == 127) return Scope::loopback;
    if (a == 10 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 100 && b >= 64 && b <= 127)) return Scope::private_net;
    if (a == 169 && b == 254) return Scope::link_local;
    return (a >= 224 && a <= 239) || a == 255 ? Scope::multicast : Scope::public_net;
}

std::string format_ipv4(const AddressBytes& bytes) {
    std::string out;
    for (std::size_t i = 0; i < 4; ++i) out += (i == 0 ? "" : ".") + std::to_string(bytes[i]);
    return out;
}

} // namespace

std::optional<AddressBytes> parse_ipv4(std::string_view text) {
    const auto parts = lapilli::text::split(text, '.');
    if (parts.size() != 4) return std::nullopt;
    AddressBytes bytes{};
    for (std::size_t i = 0; i < 4; ++i) {
        const auto value = small_number(parts[i], 255, 3);
        if (!value || (parts[i].size() > 1 && parts[i][0] == '0')) return std::nullopt;
        bytes[i] = static_cast<std::uint8_t>(*value);
    }
    return bytes;
}

std::optional<AddressBytes> parse_ipv6(std::string_view text) {
    const auto gap = text.find("::");
    std::vector<unsigned> groups;
    if (gap == std::string_view::npos) {
        const auto all = groups_of(text, true);
        if (!all || all->size() != 8) return std::nullopt;
        groups = *all;
    } else {
        const auto tail_text = text.substr(gap + 2);
        if (tail_text.find("::") != std::string_view::npos) return std::nullopt;
        const auto head = groups_of(text.substr(0, gap), false);
        const auto tail = groups_of(tail_text, true);
        if (!head || !tail || head->size() + tail->size() > 7) return std::nullopt;
        groups = *head;
        groups.resize(8 - tail->size(), 0);
        groups.insert(groups.end(), tail->begin(), tail->end());
    }
    AddressBytes bytes{};
    for (std::size_t i = 0; i < 8; ++i) {
        bytes[i * 2] = static_cast<std::uint8_t>(groups[i] >> 8);
        bytes[i * 2 + 1] = static_cast<std::uint8_t>(groups[i] & 0xff);
    }
    return bytes;
}

int ip_family(std::string_view text) {
    if (parse_ipv4(text)) return 4;
    const auto percent = text.find('%');
    if (percent != std::string_view::npos && !is_zone(text.substr(percent + 1))) return 0;
    return parse_ipv6(text.substr(0, percent)) ? 6 : 0;
}

std::string format_ipv6(const AddressBytes& bytes) {
    std::array<unsigned, 8> groups{};
    for (std::size_t i = 0; i < 8; ++i) groups[i] = static_cast<unsigned>(bytes[i * 2] << 8 | bytes[i * 2 + 1]);
    std::size_t start = 8;
    std::size_t length = 1;
    for (std::size_t i = 0; i < 8;) {
        std::size_t end = i;
        while (end < 8 && groups[end] == 0) ++end;
        if (end - i > length) {
            start = i;
            length = end - i;
        }
        i = std::max(end, i + 1);
    }
    const auto joined = [&groups](std::size_t from, std::size_t to) {
        static constexpr const char* kHex = "0123456789abcdef";
        std::string out;
        for (std::size_t i = from; i < to; ++i) {
            if (i > from) out += ':';
            std::string digits;
            for (unsigned value = groups[i]; value != 0 || digits.empty(); value /= 16) digits.insert(digits.begin(), kHex[value % 16]);
            out += digits;
        }
        return out;
    };
    return start == 8 ? joined(0, 8) : joined(0, start) + "::" + joined(start + length, 8);
}

const char* scope_name(Scope scope) {
    switch (scope) {
        case Scope::public_net: return "public";
        case Scope::private_net: return "private";
        case Scope::loopback: return "loopback";
        case Scope::link_local: return "link-local";
        case Scope::multicast: return "multicast";
        case Scope::unspecified: return "unspecified";
    }
    return "public";
}

std::optional<Scope> address_scope(const std::string& address) {
    if (const auto v4 = parse_ipv4(address)) return ipv4_scope(*v4);
    if (ip_family(address) != 6) return std::nullopt;
    const std::string lower = lapilli::text::ascii_lower(address);
    if (lower == "::") return Scope::unspecified;
    if (lower == "::1") return Scope::loopback;
    constexpr std::string_view kMapped = "::ffff:";
    if (lower.starts_with(kMapped)) {
        if (const auto v4 = parse_ipv4(std::string_view(lower).substr(kMapped.size()))) return ipv4_scope(*v4);
    }
    const unsigned head = hex_group(lower.substr(0, lower.find(':'))).value_or(0);
    if ((head & 0xffc0) == 0xfe80) return Scope::link_local;
    if ((head & 0xfe00) == 0xfc00) return Scope::private_net;
    return (head & 0xff00) == 0xff00 ? Scope::multicast : Scope::public_net;
}

std::optional<CidrRange> parse_cidr(std::string_view input) {
    const std::string text = lapilli::text::js_trim(input);
    const auto slash = text.find('/');
    const std::string address = text.substr(0, slash);
    const auto v4 = parse_ipv4(address);
    const auto bytes = v4 ? v4 : parse_ipv6(address);
    if (!bytes) return std::nullopt;
    CidrRange range;
    range.family = v4 ? 4 : 6;
    range.prefix = v4 ? 32 : 128;
    if (slash != std::string::npos) {
        const auto prefix = small_number(std::string_view(text).substr(slash + 1), range.prefix, 3);
        if (!prefix) return std::nullopt;
        range.prefix = *prefix;
    }
    range.first = range.last = *bytes;
    for (std::size_t i = 0; i < (v4 ? 4u : 16u); ++i) {
        const int kept = std::clamp(range.prefix - static_cast<int>(i) * 8, 0, 8);
        const auto host = static_cast<std::uint8_t>(0xff >> kept);
        range.first[i] = static_cast<std::uint8_t>(range.first[i] & ~host);
        range.last[i] = static_cast<std::uint8_t>(range.first[i] | host);
    }
    range.text = (v4 ? format_ipv4(range.first) : format_ipv6(range.first)) + "/" + std::to_string(range.prefix);
    return range;
}

bool overlaps(const CidrRange& a, const CidrRange& b) { return a.family == b.family && a.first <= b.last && b.first <= a.last; }

} // namespace excubitor::netwatch
