// Domain: logging
#pragma once
#include <optional>
#include <set>
#include <string>

namespace excubitor::log {
inline bool allowed_log_service(int root_fd, const std::set<std::string>& allowed, const std::string& service) {
    return !(root_fd < 0 || !allowed.contains(service) || service.empty() || service == "." || service == ".." ||
        service.find_first_of("/\\") != std::string::npos || service.find('\0') != std::string::npos);
}

// Borrow a trusted directory descriptor and the caller's pre-authorized service set.
// No default root, service discovery, HTTP registration or raw record output.
std::optional<double> last_seen_at(int root_fd, const std::set<std::string>& allowed,
                                   const std::string& service);
}
