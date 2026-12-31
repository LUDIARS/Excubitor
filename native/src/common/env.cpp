// Domain: shared-primitives
#include "common/env.hpp"

#include "common/narrow.hpp"
#include "lapilli/text.hpp"

#include <cstdlib>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <pwd.h>
#include <unistd.h>
#endif

namespace excubitor::env {

#ifdef _WIN32
std::wstring widen(std::string_view utf8) {
    const std::u16string units = lapilli::text::to_utf16(utf8);
    return std::wstring(units.begin(), units.end());
}

std::string narrow(std::wstring_view utf16) {
    const std::u16string units(utf16.begin(), utf16.end());
    return lapilli::text::to_utf8(units);
}

std::optional<std::string> get(std::string_view name) {
    const std::wstring wide_name = widen(name);
    SetLastError(ERROR_SUCCESS);
    DWORD size = GetEnvironmentVariableW(wide_name.c_str(), nullptr, 0);
    if (size == 0) {
        if (GetLastError() == ERROR_ENVVAR_NOT_FOUND) return std::nullopt;
        return std::string();
    }
    std::wstring value(size, L'\0');
    DWORD written = GetEnvironmentVariableW(wide_name.c_str(), value.data(), size);
    value.resize(written);
    return narrow(value);
}

std::string locale_lower_en_us(std::string_view text) {
    if (text.empty()) return std::string();
    const std::wstring wide = widen(text);
    const DWORD flags = LCMAP_LOWERCASE | LCMAP_LINGUISTIC_CASING;
    int size = LCMapStringEx(L"en-US", flags, wide.c_str(), excubitor::narrow<int>(wide.size()), nullptr, 0, nullptr,
                             nullptr, 0);
    if (size <= 0) return lapilli::text::ascii_lower(text);
    std::wstring lowered(static_cast<std::size_t>(size), L'\0');
    LCMapStringEx(L"en-US", flags, wide.c_str(), excubitor::narrow<int>(wide.size()), lowered.data(), size, nullptr,
                  nullptr, 0);
    return narrow(lowered);
}

long current_uid() { return 0; }
#else
std::optional<std::string> get(std::string_view name) {
    const std::string key(name);
    const char* value = std::getenv(key.c_str());
    if (value == nullptr) return std::nullopt;
    return std::string(value);
}

std::string locale_lower_en_us(std::string_view text) { return lapilli::text::ascii_lower(text); }

long current_uid() { return static_cast<long>(getuid()); }
#endif

namespace {
class ProcessReader final : public Reader {
public:
    [[nodiscard]] std::optional<std::string> get(std::string_view name) const override { return env::get(name); }
};
} // namespace

const Reader& process_reader() {
    static const ProcessReader reader;
    return reader;
}

std::string posix_tmpdir(const Reader& reader) {
    std::string path;
    for (const char* name : {"TMPDIR", "TMP", "TEMP"}) {
        auto value = reader.get(name);
        if (value && !value->empty()) {
            path = *value;
            break;
        }
    }
    if (path.empty()) path = "/tmp";
    if (path.size() > 1 && path.back() == '/') path.pop_back();
    return path;
}

std::string posix_homedir(const Reader& reader) {
    if (auto home = reader.get("HOME"); home && !home->empty()) return *home;
#ifndef _WIN32
    if (const passwd* entry = getpwuid(getuid()); entry != nullptr && entry->pw_dir != nullptr) {
        return std::string(entry->pw_dir);
    }
#endif
    return std::string();
}

} // namespace excubitor::env
