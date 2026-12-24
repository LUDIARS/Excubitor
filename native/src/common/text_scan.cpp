// Domain: shared-primitives
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
#include "common/text_scan.hpp"

namespace excubitor::text_scan {
namespace {

char16_t lower(char16_t unit) noexcept { return unit >= u'A' && unit <= u'Z' ? static_cast<char16_t>(unit + 32) : unit; }

} // namespace

bool is_space(char16_t unit) noexcept {
    return (unit >= 0x09 && unit <= 0x0d) || unit == 0x20 || unit == 0xa0 || unit == 0x1680 || (unit >= 0x2000 && unit <= 0x200a) ||
           unit == 0x2028 || unit == 0x2029 || unit == 0x202f || unit == 0x205f || unit == 0x3000 || unit == 0xfeff;
}

bool is_digit(char16_t unit) noexcept { return unit >= u'0' && unit <= u'9'; }

bool is_word(char16_t unit) noexcept { return is_digit(unit) || unit == u'_' || (lower(unit) >= u'a' && lower(unit) <= u'z'); }

bool at_boundary(std::u16string_view text, std::size_t at) noexcept {
    const bool before = at > 0 && at <= text.size() && is_word(text[at - 1]);
    const bool after = at < text.size() && is_word(text[at]);
    return before != after;
}

bool stands_at(std::u16string_view text, std::size_t at, std::string_view word) noexcept {
    if (at > text.size() || text.size() - at < word.size()) return false;
    for (std::size_t i = 0; i < word.size(); ++i) {
        if (lower(text[at + i]) != lower(static_cast<unsigned char>(word[i]))) return false;
    }
    return true;
}

std::size_t skip_while(std::u16string_view text, std::size_t at, const std::function<bool(char16_t)>& keep) {
    while (at < text.size() && keep(text[at])) ++at;
    return at;
}

std::u16string replace_all(std::u16string_view text, const Rule& rule) {
    std::u16string out;
    for (std::size_t at = 0; at < text.size();) {
        if (auto match = rule(text, at)) {
            out += match->replacement;
            at = match->end;
        } else {
            out += text[at++];
        }
    }
    return out;
}

std::vector<std::u16string> find_all(std::u16string_view text, const Rule& rule) {
    std::vector<std::u16string> out;
    for (std::size_t at = 0; at < text.size();) {
        if (const auto match = rule(text, at)) {
            out.emplace_back(text.substr(at, match->end - at));
            at = match->end;
        } else {
            ++at;
        }
    }
    return out;
}

} // namespace excubitor::text_scan
