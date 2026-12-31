// Domain: shared-primitives
// The error code names Node puts in socket error messages ("connect ENOENT <path>").
#pragma once

#include <string>

namespace excubitor::errors {

/** errno -> "ENOENT", "ECONNREFUSED", ... ("E<number>" when unknown). */
std::string posix_errno_name(int error_number);

#ifdef _WIN32
/** A Win32 error as libuv maps it for pipes (ERROR_FILE_NOT_FOUND -> "ENOENT", ...). */
std::string win32_error_name(unsigned long error);
#endif

} // namespace excubitor::errors
