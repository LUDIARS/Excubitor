// Domain: shared-primitives
// Date#getHours and the rest: a time in the computer's own time zone.
#pragma once

#include <ctime>

namespace excubitor {

inline std::tm local_time(long long ms) {
    const auto seconds = static_cast<std::time_t>(ms / 1000);
    std::tm parts{};
#ifdef _WIN32
    localtime_s(&parts, &seconds);
#else
    localtime_r(&seconds, &parts);
#endif
    return parts;
}

} // namespace excubitor
