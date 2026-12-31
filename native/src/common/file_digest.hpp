// Domain: shared-primitives
// SHA-256 of a file that may be too large to hold.
#pragma once

#include <string>

namespace excubitor {

/** Lower-case hex. Throws std::runtime_error when the file cannot be read. */
std::string file_sha256(const std::string& path);

} // namespace excubitor
