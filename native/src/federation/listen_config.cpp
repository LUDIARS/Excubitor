// Domain: federation
#include "federation/listen_config.hpp"
#include <boost/asio/ip/address.hpp>
#include <charconv>

namespace excubitor::federation {
namespace {
using Text = std::string_view;
Text trim(Text s) {
    constexpr Text spaces = " \t\n\r\f\v";
    auto pos = s.find_first_not_of(spaces);
    return pos == Text::npos ? Text{} : s.substr(pos, s.find_last_not_of(spaces) - pos + 1);
}
std::vector<Text> entries(Text s) {
    std::vector<Text> result;
    while (!s.empty()) {
        auto end = s.find(',');
        auto item = trim(s.substr(0, end));
        if (!item.empty()) result.push_back(item);
        if (end == Text::npos) break;
        s.remove_prefix(end + 1);
    }
    return result;
}
int number(Text s) {
    if (s.empty() || s.front() < '0' || s.front() > '9') return -1;
    int value = 0;
    auto end = s.data() + s.size();
    auto result = std::from_chars(s.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end ? value : -1;
}
std::optional<boost::asio::ip::address> literal(Text s) {
    if (s.empty() || s.find('%') != Text::npos || s.find('\0') != Text::npos) return {};
    boost::system::error_code error;
    auto address = boost::asio::ip::make_address(std::string(s), error);
    if (error) return {};
    return address;
}
}

Config parse_listen(Text listen, Text allow, std::optional<int> port) {
    if (trim(listen).empty()) return {};
    const Config invalid{Config::State::invalid, {}, {}};
    Config result;
    for (auto entry : entries(listen)) {
        Text host = entry;
        int p = port.value_or(0);
        if (entry.starts_with('[')) {
            auto close = entry.find(']');
            if (close == Text::npos) return invalid;
            host = entry.substr(1, close - 1);
            auto tail = entry.substr(close + 1);
            if (!tail.empty()) {
                if (!tail.starts_with(':')) return invalid;
                p = number(tail.substr(1));
            }
        } else if (auto sep = entry.find(':'); sep != Text::npos && sep == entry.rfind(':')) {
            host = entry.substr(0, sep);
            p = number(entry.substr(sep + 1));
        }
        auto ip = literal(host);
        if (!ip || ip->is_unspecified() || p < 1 || p > 65535) return invalid;
        if (ip->is_v6() && ip->to_v6().is_v4_mapped()) return invalid;
        result.addresses.push_back({std::string(host), p});
    }
    if (trim(allow).empty()) allow = "100.64.0.0/10,fd7a:115c:a1e0::/48,127.0.0.0/8,::1/128";
    for (auto entry : entries(allow)) {
        auto sep = entry.find('/');
        auto net = entry.substr(0, sep);
        auto ip = literal(net);
        if (!ip) return invalid;
        int width = ip->is_v6() ? 128 : 32;
        int prefix = sep == Text::npos ? width : number(entry.substr(sep + 1));
        if (prefix < 0 || prefix > width) return invalid;
        result.allow.push_back({std::string(net), prefix, ip->is_v6()});
    }
    if (result.addresses.empty() || result.allow.empty()) return invalid;
    result.state = Config::State::configured;
    return result;
}
}
