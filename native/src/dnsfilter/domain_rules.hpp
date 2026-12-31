// Domain: dns-filter
#pragma once
#include <array>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace excubitor::dnsfilter {
enum class Source { allowlist, api, config, doh, none };
struct Decision { bool allowed; Source source; std::string rule; };
std::optional<std::string> normalize(std::string input);
class Rules {
    std::array<std::set<std::string>, 4> groups_;
public:
    // In priority order: allowed, API, configuration, DoH.
    explicit Rules(const std::array<std::vector<std::string>, 4>& lists);
    std::optional<Decision> decide(const std::string& canonical_name) const;
};
}
