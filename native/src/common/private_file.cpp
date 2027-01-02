// Domain: shared-primitives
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
#include <sys/stat.h>
#include <unistd.h>
#endif
#ifdef __linux__
#include <sys/file.h>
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

void append(const std::filesystem::path& path, std::string_view text) {
    const HANDLE file = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("open " + lapilli::fs::to_utf8(path) + ": " + std::system_category().message(static_cast<int>(GetLastError())));
    }
    DWORD written = 0;
    const bool ok = WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr) && written == text.size();
    const DWORD error = GetLastError();
    CloseHandle(file);
    if (!ok) throw std::runtime_error("append " + lapilli::fs::to_utf8(path) + ": " + std::system_category().message(static_cast<int>(error)));
}

void make_folder(const std::filesystem::path& path) { std::filesystem::create_directory(path); }

#else

/** False when not all of it could be written; errno says why. */
bool write_all(int fd, std::string_view text) {
    while (!text.empty()) {
        const auto written = ::write(fd, text.data(), text.size());
        if (written < 0 && errno == EINTR) continue;
        if (written <= 0) return false;
        text.remove_prefix(static_cast<std::size_t>(written));
    }
    return true;
}

void append(const std::filesystem::path& path, std::string_view text) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) throw std::runtime_error("open " + path.string() + ": " + std::generic_category().message(errno));
    const bool ok = write_all(fd, text);
    const int error = errno;
    ::close(fd);
    if (!ok) throw std::runtime_error("append " + path.string() + ": " + std::generic_category().message(error));
}

void make_folder(const std::filesystem::path& path) {
    if (::mkdir(path.c_str(), 0700) != 0 && errno != EEXIST) {
        throw std::runtime_error("mkdir " + path.string() + ": " + std::generic_category().message(errno));
    }
}

bool create_new(const std::filesystem::path& path, std::string_view text) {
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        if (errno == EEXIST) return false;
        throw std::runtime_error("create " + path.string() + ": " + std::generic_category().message(errno));
    }
    const bool ok = write_all(fd, text) && ::fsync(fd) == 0;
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

void create_private_folder(const std::string& path) {
    std::filesystem::path made;
    for (const auto& part : lapilli::fs::from_utf8(path)) {
        made /= part;
        if (!made.has_relative_path() || std::filesystem::is_directory(made)) continue;
        make_folder(made);
    }
}

const std::string& create_private_parent(const std::string& path) {
    const auto parent = lapilli::fs::from_utf8(path).parent_path();
    if (!parent.empty()) create_private_folder(lapilli::fs::to_utf8(parent));
    return path;
}

void append_private_file(const std::string& path, std::string_view text) { append(lapilli::fs::from_utf8(path), text); }

#ifdef __linux__
FolderLock::FolderLock(const std::string& file)
    : folder_(::open(lapilli::fs::from_utf8(create_private_parent(file)).parent_path().c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)) {
    if (folder_ >= 0 && ::flock(folder_, LOCK_EX) == 0) return;
    if (folder_ >= 0) ::close(folder_);
    throw std::runtime_error("the folder cannot be locked: " + file);
}
FolderLock::~FolderLock() { ::close(folder_); }
#else
FolderLock::FolderLock(const std::string&) {}
FolderLock::~FolderLock() = default;
#endif

} // namespace excubitor
