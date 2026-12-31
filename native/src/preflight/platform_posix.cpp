// Domain: startup-preflight
#include "preflight/platform.hpp"

#include <array>

#include <sys/stat.h>
#include <unistd.h>

namespace excubitor::preflight::platform {
namespace {

#ifdef __linux__
constexpr bool kLinux = true;
#else
constexpr bool kLinux = false;
#endif

} // namespace

std::span<const std::string_view> program_endings() noexcept {
    static constexpr std::array<std::string_view, 1> kEndings{""};
    return kEndings;
}

char path_separator() noexcept { return ':'; }

bool is_program(const std::string& path) {
    struct stat info{};
    return ::stat(path.c_str(), &info) == 0 && S_ISREG(info.st_mode) && ::access(path.c_str(), X_OK) == 0;
}

bool is_writable_folder(const std::string& path) { return ::access(path.c_str(), W_OK | X_OK) == 0; }

std::optional<std::string> key_file_problem(const std::string& path) {
    struct stat info{};
    if (!kLinux || ::lstat(path.c_str(), &info) != 0) return std::nullopt;
    if (!S_ISREG(info.st_mode) || info.st_nlink != 1) return "鍵が普通のファイルではない";
    if (info.st_uid != ::geteuid()) return "鍵の持ち主が、検査した利用者と違う";
    if ((info.st_mode & 0077) != 0) return "鍵をほかの利用者が読み書きできる";
    return std::nullopt;
}

bool creates_missing_keys() noexcept { return kLinux; }
bool asks_source_peer() noexcept { return kLinux; }

} // namespace excubitor::preflight::platform
