// Domain: dns-filter
// Which names are answered with "unknown" (src/dnsfilter/domain-rules.ts). A rule covers its domain and all below it; what is
// allowed wins over what is blocked.
#pragma once

#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace excubitor::dnsfilter {

struct DomainRead {
    /** Lower case, without "*." in front and "." behind; empty when refused. */
    std::string domain;
    std::string refusal;
};
/** normalizeDomain */
DomainRead read_domain(const std::string& text);

class DomainSet {
public:
    DomainSet() = default;
    explicit DomainSet(std::vector<std::string> domains) : domains_(domains.begin(), domains.end()) {}
    [[nodiscard]] std::size_t size() const { return domains_.size(); }
    /** The rule a name (lower case, no last dot) falls under. */
    [[nodiscard]] std::optional<std::string> match(const std::string& name) const;

private:
    std::unordered_set<std::string> domains_;
};

/** The known entrances to encrypted DNS: with these names unknown, browsers and systems go on using this filter. */
const std::vector<std::string>& known_doh_domains();

struct RuleBook {
    DomainSet allowed;
    /** From the API, from the configuration, the encrypted ones; looked at in this order. */
    DomainSet api;
    DomainSet config;
    DomainSet doh;
};

struct Decision {
    bool blocked = false;
    std::optional<std::string> rule;
    /** allowlist, api, config or doh */
    std::optional<std::string> source;
};
Decision decide(const std::string& name, const RuleBook& book);

} // namespace excubitor::dnsfilter
