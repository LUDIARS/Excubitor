// Domain: http-api
#include "backend/observation_owner.hpp"
#include "backend/native_owned.hpp"
#include <atomic>
#include <filesystem>
#include <lapilli/fs.hpp>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <stdexcept>

namespace excubitor::backend {
namespace {
std::atomic_flag active = ATOMIC_FLAG_INIT;
}

BackendLease::BackendLease(const std::string& root) {
    const auto dir = lapilli::fs::from_utf8(root) / "data";
    std::filesystem::create_directories(dir);
    const auto path = dir / "excubitor-backend.lock";
    // The direct child inherits the reservation as well. Never unlink on
    // release: replacements must contend on the same file while a handle lives.
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, &sa, OPEN_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) throw std::runtime_error("backend lease unavailable");
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle_, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        CloseHandle(handle_);
        throw std::runtime_error("invalid backend lease");
    }
#else
    fd_ = ::open(path.c_str(), O_RDWR | O_CREAT | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (fd_ < 0) throw std::runtime_error("backend lease unavailable");
    struct stat info{};
    if (::fstat(fd_, &info) != 0 || !S_ISREG(info.st_mode) || ::flock(fd_, LOCK_EX | LOCK_NB) != 0) {
        ::close(fd_);
        throw std::runtime_error("backend lease unavailable");
    }
#endif
}

BackendLease::~BackendLease() {
#ifdef _WIN32
    CloseHandle(handle_);
#else
    ::close(fd_);
#endif
}

ObservationOwner::ObservationOwner(Mode mode) : mode_(mode) {
    if (active.test_and_set()) throw std::logic_error("observation owner already active");
}

ObservationOwner::~ObservationOwner() { active.clear(); }
} // namespace excubitor::backend
