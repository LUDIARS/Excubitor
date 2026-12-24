// Domain: dns-filter
#include "dnsfilter/rules.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <utility>

namespace excubitor::dnsfilter {
namespace {

constexpr std::size_t kLongestDomain = 253;
constexpr std::size_t kLongestLabel = 63;

bool is_label(const std::string& label) {
    const auto inner = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; };
    return !label.empty() && label.size() <= kLongestLabel && std::all_of(label.begin(), label.end(), inner) && label.front() != '-' && label.back() != '-';
}

} // namespace

DomainRead read_domain(const std::string& text) {
    std::string domain = lapilli::text::ascii_lower(lapilli::text::js_trim(text));
    if (domain.starts_with("*.")) domain.erase(0, 2);
    if (domain.ends_with('.')) domain.pop_back();
    if (domain.empty()) return {{}, "ドメインが空"};
    if (lapilli::text::js_length(domain) > kLongestDomain) return {{}, "ドメインは " + std::to_string(kLongestDomain) + " 文字まで"};
    const auto labels = lapilli::text::split(domain, '.');
    if (!std::all_of(labels.begin(), labels.end(), is_label)) {
        return {{}, "ドメインとして読めない (英数字・ハイフン・下線のラベルを . でつなぐ。 日本語ドメインは xn-- 形式で)"};
    }
    return {domain, {}};
}

std::optional<std::string> DomainSet::match(const std::string& name) const {
    for (std::string candidate = name;;) {
        if (domains_.contains(candidate)) return candidate;
        const auto dot = candidate.find('.');
        if (dot == std::string::npos) return std::nullopt;
        candidate.erase(0, dot + 1);
    }
}

const std::vector<std::string>& known_doh_domains() {
    // The first is Firefox's canary, the next two are iCloud Private Relay's: unknown, they switch both off.
    static const std::vector<std::string> kDomains{"use-application-dns.net", "mask.icloud.com",      "mask-h2.icloud.com",      "dns.google",
                                                   "cloudflare-dns.com",      "dns.quad9.net",        "doh.opendns.com",         "dns.adguard-dns.com",
                                                   "dns.nextdns.io",          "doh.cleanbrowsing.org", "doh.mullvad.net",         "dns.controld.com"};
    return kDomains;
}

Decision decide(const std::string& name, const RuleBook& book) {
    if (const auto rule = book.allowed.match(name)) return {false, rule, "allowlist"};
    for (const auto& [source, set] : {std::pair("api", &book.api), std::pair("config", &book.config), std::pair("doh", &book.doh)}) {
        if (const auto rule = set->match(name)) return {true, rule, source};
    }
    return {};
}

} // namespace excubitor::dnsfilter
