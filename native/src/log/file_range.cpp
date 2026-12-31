// Domain: logging
#include "log/file_range.hpp"

#include <lapilli/fs.hpp>

#include <filesystem>
#include <stdexcept>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif

namespace excubitor::log {
namespace {

#ifdef _WIN32

class File {
public:
    explicit File(const std::string& path)
        : handle_(CreateFileW(lapilli::fs::from_utf8(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr)) {
        if (handle_ == INVALID_HANDLE_VALUE) throw std::runtime_error("open " + path + ": " + std::system_category().message(static_cast<int>(GetLastError())));
    }
    ~File() { CloseHandle(handle_); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    /** 0 at the end. */
    std::size_t read(char* buffer, std::size_t length, std::uint64_t offset) {
        OVERLAPPED at{};
        at.Offset = static_cast<DWORD>(offset);
        at.OffsetHigh = static_cast<DWORD>(offset >> 32);
        DWORD got = 0;
        if (ReadFile(handle_, buffer, static_cast<DWORD>(length), &got, &at)) return got;
        const DWORD error = GetLastError();
        if (error == ERROR_HANDLE_EOF) return 0;
        throw std::runtime_error("read: " + std::system_category().message(static_cast<int>(error)));
    }

private:
    HANDLE handle_;
};

#else

class File {
public:
    explicit File(const std::string& path) : fd_(::open(path.c_str(), O_RDONLY | O_CLOEXEC)) {
        if (fd_ < 0) throw std::runtime_error("open " + path + ": " + std::generic_category().message(errno));
    }
    ~File() { ::close(fd_); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    std::size_t read(char* buffer, std::size_t length, std::uint64_t offset) {
        for (;;) {
            const auto got = ::pread(fd_, buffer, length, static_cast<off_t>(offset));
            if (got >= 0) return static_cast<std::size_t>(got);
            if (errno != EINTR) throw std::runtime_error("read: " + std::generic_category().message(errno));
        }
    }

private:
    int fd_;
};

#endif

std::string_view without_cr(std::string_view line) { return !line.empty() && line.back() == '\r' ? line.substr(0, line.size() - 1) : line; }

} // namespace

std::optional<std::uint64_t> file_size(const std::string& path) {
    std::error_code ec;
    const auto size = std::filesystem::file_size(lapilli::fs::from_utf8(path), ec);
    if (!ec) return size;
    if (ec == std::errc::no_such_file_or_directory || ec == std::errc::not_a_directory) return std::nullopt;
    throw std::runtime_error("stat " + path + ": " + ec.message());
}

std::string read_range(const std::string& path, std::uint64_t offset, std::size_t length) {
    File file(path);
    std::string out(length, '\0');
    std::size_t filled = 0;
    while (filled < length) {
        const auto got = file.read(out.data() + filled, length - filled, offset + filled);
        if (got == 0) break;
        filled += got;
    }
    out.resize(filled);
    return out;
}

void for_each_line(const std::string& path, const std::function<void(std::string_view)>& work) {
    File file(path);
    std::string buffer(256 * 1024, '\0');
    std::string rest;
    std::uint64_t offset = 0;
    for (;;) {
        const auto got = file.read(buffer.data(), buffer.size(), offset);
        if (got == 0) break;
        offset += got;
        std::string_view piece(buffer.data(), got);
        for (auto end = piece.find('\n'); end != std::string_view::npos; end = piece.find('\n')) {
            if (rest.empty()) work(without_cr(piece.substr(0, end)));
            else {
                rest.append(piece.substr(0, end));
                work(without_cr(rest));
                rest.clear();
            }
            piece.remove_prefix(end + 1);
        }
        rest.append(piece);
    }
    if (!rest.empty()) work(without_cr(rest));
}

} // namespace excubitor::log
