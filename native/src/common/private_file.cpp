#include "common/private_file.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace excubitor {
namespace {

#ifdef _WIN32

bool create_new(const std::filesystem::path& path, std::string_view text) {
    const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_EXISTS || error == ERROR_ALREADY_EXISTS) return false;
        throw std::runtime_error("create " + lapilli::fs::to_utf8(path) + ": " + std::system_category().message(static_cast<int>(error)));
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size() && FlushFileBuffers(file);
    const DWORD error = GetLastError();
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(path.c_str());
        throw std::runtime_error("write " + lapilli::fs::to_utf8(path) + ": " + std::system_category().message(static_cast<int>(error)));
    }
    return true;
}

#else

bool create_new(const std::filesystem::path& path, std::string_view text) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (errno == EEXIST) return false;
        throw std::runtime_error("create " + path.string() + ": " + std::generic_category().message(errno));
    }
    bool ok = true;
    while (ok && !text.empty()) {
        const auto written = ::write(fd, text.data(), text.size());
        if (written < 0 && errno == EINTR) continue;
        ok = written > 0;
        if (ok) text.remove_prefix(static_cast<std::size_t>(written));
    }
    ok = ok && ::fsync(fd) == 0;
    const int error = errno;
    ::close(fd);
    if (!ok) {
        ::unlink(path.c_str());
        throw std::runtime_error("write " + path.string() + ": " + std::generic_category().message(error));
    }
    return true;
}

#endif

} // namespace

bool create_private_file(const std::string& path, std::string_view text) {
    const auto target = lapilli::fs::from_utf8(path);
    if (target.has_parent_path()) std::filesystem::create_directories(target.parent_path());
    return create_new(target, text);
}

void replace_private_file(const std::string& path, std::string_view text) {
    const std::string temporary = path + "." + lapilli::crypto::random_hex(6) + ".tmp";
    (void)create_private_file(temporary, text);
    std::error_code ec;
    // On Windows another process may be reading the old file at this moment.
    for (int attempt = 0; attempt < 20; ++attempt) {
        std::filesystem::rename(lapilli::fs::from_utf8(temporary), lapilli::fs::from_utf8(path), ec);
        if (!ec || ec != std::errc::permission_denied) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!ec) return;
    std::error_code ignored;
    std::filesystem::remove(lapilli::fs::from_utf8(temporary), ignored);
    throw std::runtime_error("replace " + path + ": " + ec.message());
}

} // namespace excubitor
