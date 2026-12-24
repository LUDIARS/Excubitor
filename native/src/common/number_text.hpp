// Domain: shared-primitives
// Text to integer, the whole text or nothing (RULE_CODE_CPP C2.2). std::stoi and its family skip leading
// spaces and ignore what follows the digits; these do neither.
#pragma once

#include <charconv>
#include <concepts>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace excubitor {

/** `text` as an integer in `base`: digits, with '-' in front for a signed type. nullopt when anything else is in it or it does not fit T. */
template <std::integral T>
[[nodiscard]] std::optional<T> parse_integer(std::string_view text, int base = 10) {
    T value{};
    const char* const end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value, base);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return std::nullopt;
    return value;
}

/** parse_integer() for text whose shape the caller has already checked; throws std::out_of_range when it is no such integer after all. */
template <std::integral T>
[[nodiscard]] T require_integer(std::string_view text, int base = 10) {
    if (const auto value = parse_integer<T>(text, base)) return *value;
    throw std::out_of_range("not an integer within its range");
}

} // namespace excubitor
