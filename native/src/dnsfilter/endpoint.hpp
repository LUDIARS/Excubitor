// Domain: dns-filter
#pragma once
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::dnsfilter {
struct Endpoint {
    std::string host;
    int port;
    int family;
};

// Syntax only. This neither authorizes a listener nor selects an upstream.
std::optional<Endpoint> parse_endpoint(std::string_view input);

// Preserve input order. Empty fields are ignored, but an empty list, a
// malformed endpoint or a duplicate invalidates the entire list.
std::optional<std::vector<Endpoint>> parse_endpoint_list(std::string_view input);
}
