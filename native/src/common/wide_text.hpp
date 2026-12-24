// Domain: shared-primitives
// @spec Excubitor の C++ 移行 (native/) / 段4以降の分け方
// What Windows tells in UTF-16 (the names of programs), as the UTF-8 the rest of Excubitor uses: the one place for it
// (RULE_CODE_CPP C2.13). Half a surrogate pair becomes U+FFFD, because a name that cannot be read is still listed.
#pragma once

#ifdef _WIN32
#include "common/narrow.hpp"

#include <windows.h>

#include <cstddef>
#include <string>
#include <string_view>

namespace excubitor {

[[nodiscard]] inline std::string narrow_utf8(std::wstring_view text) {
    if (text.empty()) return {};
    const int length = narrow<int>(text.size());
    const int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), length, nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), length, out.data(), size, nullptr, nullptr);
    return out;
}

} // namespace excubitor
#endif
