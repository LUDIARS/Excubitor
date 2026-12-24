// Domain: shared-primitives
// What a JavaScript regular expression over UTF-16 text needs and std::regex does not have: \s with all of
// Unicode's spaces, \b, and look-behind. A rule is a function that looks at one position.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::text_scan {

/** \s */
bool is_space(char16_t unit) noexcept;
/** \w */
bool is_word(char16_t unit) noexcept;
bool is_digit(char16_t unit) noexcept;
/** \b at `at` */
bool at_boundary(std::u16string_view text, std::size_t at) noexcept;
/** Whether `word` (ASCII) stands at `at`, whatever its case. */
bool stands_at(std::u16string_view text, std::size_t at, std::string_view word) noexcept;
/** The first position from `at` on where `keep` says no. */
std::size_t skip_while(std::u16string_view text, std::size_t at, const std::function<bool(char16_t)>& keep);

struct Match {
    std::size_t end = 0;
    std::u16string replacement;
};
/** A match that begins at `at`; its end must be behind `at`. */
using Rule = std::function<std::optional<Match>(std::u16string_view text, std::size_t at)>;

/** String#replace(/…/g, …): leftmost first, never overlapping. */
std::u16string replace_all(std::u16string_view text, const Rule& rule);
/** String#match(/…/g) */
std::vector<std::u16string> find_all(std::u16string_view text, const Rule& rule);

} // namespace excubitor::text_scan
