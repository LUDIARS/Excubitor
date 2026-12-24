// Domain: local-control
// @spec Local control operations and test plan
// Newline-delimited JSON frames (src/local-control/line-framer.ts): lines end at '\n', a trailing
// '\r' is dropped, empty lines are skipped, and a line or the pending remainder longer than the
// limit (UTF-8 bytes) is an error.
#pragma once

#include <cstddef>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace excubitor::local_control {

inline constexpr std::size_t kMaxLineBytes = 64 * 1024;

class LineTooLongError : public std::runtime_error {
public:
    explicit LineTooLongError(std::size_t max_bytes)
        : std::runtime_error("local-control frame exceeds " + std::to_string(max_bytes) + " bytes") {}
};

class NewlineJsonFramer {
public:
    explicit NewlineJsonFramer(std::size_t max_bytes = kMaxLineBytes) : max_bytes_(max_bytes) {}

    /** Adds received bytes; returns the complete lines. Throws LineTooLongError. */
    std::vector<std::string> push(std::string_view chunk);

private:
    std::size_t max_bytes_;
    std::string pending_;
};

} // namespace excubitor::local_control
