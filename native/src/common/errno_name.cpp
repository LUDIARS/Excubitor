// Domain: shared-primitives
#include "common/errno_name.hpp"

#include <cerrno>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

namespace excubitor::errors {

std::string posix_errno_name(int error_number) {
    static const std::pair<int, const char*> names[] = {
        {ENOENT, "ENOENT"},           {ECONNREFUSED, "ECONNREFUSED"}, {EACCES, "EACCES"},
        {EPERM, "EPERM"},             {ENOTSOCK, "ENOTSOCK"},         {ETIMEDOUT, "ETIMEDOUT"},
        {EAGAIN, "EAGAIN"},           {ECONNRESET, "ECONNRESET"},     {EPIPE, "EPIPE"},
        {ENAMETOOLONG, "ENAMETOOLONG"}, {ENOTDIR, "ENOTDIR"},         {EINVAL, "EINVAL"},
        {EMFILE, "EMFILE"},           {ENFILE, "ENFILE"},             {ENOMEM, "ENOMEM"},
        {EADDRNOTAVAIL, "EADDRNOTAVAIL"}, {EINTR, "EINTR"},           {EBUSY, "EBUSY"},
    };
    for (const auto& [number, name] : names) {
        if (number == error_number) return name;
    }
    return "E" + std::to_string(error_number);
}

#ifdef _WIN32
std::string win32_error_name(unsigned long error) {
    switch (error) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_NAME:
        return "ENOENT";
    case ERROR_ACCESS_DENIED:
        return "EPERM";
    case ERROR_SEM_TIMEOUT:
        return "ETIMEDOUT";
    case ERROR_PIPE_BUSY:
        return "EBUSY";
    case ERROR_BROKEN_PIPE:
    case ERROR_NO_DATA:
    case ERROR_PIPE_NOT_CONNECTED:
        return "EPIPE";
    case ERROR_NOT_ENOUGH_MEMORY:
    case ERROR_OUTOFMEMORY:
        return "ENOMEM";
    case ERROR_TOO_MANY_OPEN_FILES:
        return "EMFILE";
    default:
        return "UNKNOWN";
    }
}
#endif

} // namespace excubitor::errors
