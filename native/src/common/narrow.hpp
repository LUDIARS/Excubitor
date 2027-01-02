// Domain: shared-primitives
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
// A size or count in the narrower type a C API or a wire format takes (RULE_CODE_CPP C2.6).
#pragma once

#include <concepts>
#include <stdexcept>
#include <utility>

namespace excubitor {

/** `value` as To; throws std::out_of_range when To cannot hold it, instead of cutting it off. */
template <std::integral To, std::integral From>
[[nodiscard]] constexpr To narrow(From value) {
    if (!std::in_range<To>(value)) throw std::out_of_range("a size does not fit the type that takes it");
    return static_cast<To>(value);
}

} // namespace excubitor
