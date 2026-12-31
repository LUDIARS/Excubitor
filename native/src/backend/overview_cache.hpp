// Domain: http-api
#pragma once
#include "backend/http_relay.hpp"
#include <mutex>

namespace excubitor::backend {
// One per backend lifetime. Only the verified child owns observation and
// federation. HTTP readers never trigger refresh or re-date observations.
class OverviewCache {
public:
    static constexpr std::size_t max_bytes = 4u << 20;
    void clear();
    std::uint64_t generation() const;
    bool publish(std::uint64_t generation, int status, std::string_view body);
    LocalResponse read() const;
private:
    mutable std::mutex mutex_;
    std::uint64_t generation_ = 0;
    std::string snapshot_;
};
} // namespace excubitor::backend
