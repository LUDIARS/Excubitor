// Domain: shared-primitives
// Process environment and platform facts, read the way Node reads them (process.env,
// os.tmpdir(), os.homedir(), process.getuid()). Strings are UTF-8 on every platform.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace excubitor::env {

/** process.env[name]: nullopt when unset, "" when set to an empty value. Case-insensitive on Windows. */
std::optional<std::string> get(std::string_view name);

/** Reads variables; tests substitute their own. */
struct Reader {
    virtual ~Reader() = default;
    [[nodiscard]] virtual std::optional<std::string> get(std::string_view name) const = 0;
};

/** The real process environment. */
const Reader& process_reader();

/** os.tmpdir(): TMPDIR / TMP / TEMP, then /tmp, without a trailing slash (POSIX rules). */
std::string posix_tmpdir(const Reader& reader);
/** os.homedir() on POSIX: HOME, else the passwd entry. */
std::string posix_homedir(const Reader& reader);
/** process.getuid() (0 on Windows, where Node has no getuid). */
long current_uid();

/** String#toLocaleLowerCase('en-US') (full Unicode mapping on Windows; ASCII elsewhere). */
std::string locale_lower_en_us(std::string_view text);

#ifdef _WIN32
std::wstring widen(std::string_view utf8);
std::string narrow(std::wstring_view utf16);
#endif

} // namespace excubitor::env
