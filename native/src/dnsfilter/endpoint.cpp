// Domain: dns-filter
#include "dnsfilter/endpoint.hpp"
#include <boost/asio/ip/address.hpp>
#include <lapilli/text.hpp>
#include <charconv>
#include <set>
#include <utility>

namespace excubitor::dnsfilter {
std::optional<Endpoint> parse_endpoint(std::string_view input) {
    const auto trimmed = lapilli::text::js_trim(input);
    std::string_view host = trimmed;
    // Reject scope identifiers before invoking any platform address parser.
    if (host.empty() || host.find('%') != host.npos || host.find('\0') != host.npos)
        return std::nullopt;

    std::optional<std::string_view> digits;
    boost::system::error_code error;
    if (host.front() == '[') {
        const auto close = host.find(']');
        if (close == host.npos) return std::nullopt;
        const auto suffix = host.substr(close + 1);
        if (!suffix.empty()) {
            if (suffix.front() != ':') return std::nullopt;
            digits = suffix.substr(1);
        }
        host = host.substr(1, close - 1);
    } else if (const auto colon = host.rfind(':'); colon != host.npos) {
        // A complete bare IPv6 literal takes precedence over splitting off a port.
        boost::asio::ip::make_address_v6(trimmed, error);
        if (error) {
            digits = host.substr(colon + 1);
            host = host.substr(0, colon);
        }
    }
    if (!digits) return std::nullopt;
    int port{};
     {
        if (digits->empty() || digits->size() > 5 || digits->find_first_not_of("0123456789") != digits->npos)
            return std::nullopt;
        const auto end = digits->data() + digits->size();
        const auto parsed = std::from_chars(digits->data(), end, port);
        if (parsed.ec != std::errc{} || parsed.ptr != end || port < 1 || port > 65535)
            return std::nullopt;
    }
    std::string literal(host);
    const auto address = boost::asio::ip::make_address(literal, error);
    if (error) return std::nullopt;
    // Preserve spelling for downstream string comparison, as in parseEndpoint.
    for (char& c : literal)
        if (c >= 'A' && c <= 'F') c += 'a' - 'A';
    return Endpoint{std::move(literal), port, address.is_v4() ? 4 : 6};
}

std::optional<std::vector<Endpoint>> parse_endpoint_list(std::string_view input) {
    std::vector<Endpoint> endpoints;
    std::set<std::pair<std::string, int>> seen;
    while (!input.empty()) {
        const auto comma = input.find(',');
        const auto item = lapilli::text::js_trim(input.substr(0, comma));
        if (!item.empty()) {
            auto endpoint = parse_endpoint(item);
            // Node sameEndpoint compares the parsed spelling, not IP bytes.
            if (!endpoint || !seen.emplace(endpoint->host, endpoint->port).second)
                return std::nullopt;
            endpoints.push_back(std::move(*endpoint));
        }
        if (comma == input.npos) break;
        input.remove_prefix(comma + 1);
    }
    if (endpoints.empty()) return std::nullopt;
    return endpoints;
}
}
