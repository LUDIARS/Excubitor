// Domain: startup-preflight
#include "preflight/platform.hpp"

#include <lapilli/fs.hpp>

#include <array>
#include <filesystem>
#include <system_error>

#include <io.h>

namespace excubitor::preflight::platform {

std::span<const std::string_view> program_endings() noexcept {
    // What CreateProcess and cmd.exe complete.
    static constexpr std::array<std::string_view, 5> kEndings{"", ".exe", ".cmd", ".bat", ".com"};
    return kEndings;
}

char path_separator() noexcept { return ';'; }

bool is_program(const std::string& path) {
    std::error_code ec;
    return std::filesystem::is_regular_file(lapilli::fs::from_utf8(path), ec);
}

bool is_writable_folder(const std::string& path) {
    constexpr int kWrite = 2;
    return ::_waccess(lapilli::fs::from_utf8(path).c_str(), kWrite) == 0;
}

std::optional<std::string> key_file_problem(const std::string&) { return std::nullopt; }
bool creates_missing_keys() noexcept { return false; }
bool asks_source_peer() noexcept { return false; }

} // namespace excubitor::preflight::platform
