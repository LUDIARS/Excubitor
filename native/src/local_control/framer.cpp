// Domain: local-control
// @spec Local control operations and test plan
#include "local_control/framer.hpp"

namespace excubitor::local_control {

std::vector<std::string> NewlineJsonFramer::push(std::string_view chunk) {
    pending_.append(chunk);
    std::vector<std::string> lines;
    std::size_t newline = pending_.find('\n');
    while (newline != std::string::npos) {
        std::string raw = pending_.substr(0, newline);
        pending_.erase(0, newline + 1);
        if (raw.size() > max_bytes_) throw LineTooLongError(max_bytes_);
        if (!raw.empty() && raw.back() == '\r') raw.pop_back();
        if (!raw.empty()) lines.push_back(std::move(raw));
        newline = pending_.find('\n');
    }
    if (pending_.size() > max_bytes_) throw LineTooLongError(max_bytes_);
    return lines;
}

} // namespace excubitor::local_control
