// Domain: dns-filter
#include "dnsfilter/domain_rules.hpp"
#include <stdexcept>

namespace excubitor::dnsfilter {
std::optional<std::string> normalize(std::string s) {
    constexpr auto spaces = " \r\n\t\f\v";
    s.erase(s.find_last_not_of(spaces) + 1);
    s.erase(0, s.find_first_not_of(spaces));
    if (s.starts_with("*.")) s.erase(0, 2);
    if (s.ends_with('.')) s.pop_back();
    if (s.empty() || s.size() > 253) return {};
    int length = 0;
    bool dash = false;
    for (char& c : s) {
        if (c == '.') {
            if (!length || dash) return {};
            length = 0;
            continue;
        }
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        dash = c == '-';
        if (dash && !length) return {};
        if (!dash && c != '_' && !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9')) return {};
        if (++length > 63) return {};
    }
    if (!length || dash) return {};
    return s;
}

Rules::Rules(const std::array<std::vector<std::string>, 4>& lists) {
    for (size_t i = 0; i < groups_.size(); ++i) {
        for (const auto& entry : lists[i]) {
            auto rule = normalize(entry);
            if (!rule) throw std::invalid_argument("invalid domain rule");
            groups_[i].insert(*rule);
        }
    }
}

std::optional<Decision> Rules::decide(const std::string& name) const {
    if (normalize(name) != name) return {};
    for (size_t i = 0; i < groups_.size(); ++i) {
        size_t start = 0;
        for (;;) {
            auto found = groups_[i].find(name.substr(start));
            if (found != groups_[i].end()) return Decision{i == 0, static_cast<Source>(i), *found};
            auto dot = name.find('.', start);
            if (dot == std::string::npos) break;
            start = dot + 1;
        }
    }
    return Decision{true, Source::none, {}};
}
}
