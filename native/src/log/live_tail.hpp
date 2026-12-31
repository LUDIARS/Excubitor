// Domain: logging
#pragma once
#include "log/observation.hpp"
#include <chrono>

namespace excubitor::log {
// One caller, one pre-authorized directory and service. No automatic discovery.
// Only fixed-size metadata reaches the ring. No reader thread or retained FD.
class LiveTail {
public:
    explicit LiveTail(std::string service, bool exact_labels=false) : code_(std::move(service)), exact_labels_(exact_labels) {}
    LiveTail(const LiveTail&) = delete;
    LiveTail& operator=(const LiveTail&) = delete;
    bool poll(int root, const std::set<std::string>& allowed, std::chrono::sys_time<std::chrono::milliseconds> now,
              Ring& ring);
    void stop();

private:
    const std::string code_;
    const bool exact_labels_;
    std::string day_;
    std::uint64_t directory_ = 0, device_ = 0;
    struct Cursor {
        std::uint64_t inode = 0, device = 0, offset = 0;
        bool discard = false;
        std::string partial;
    } cursor_;
    bool drain(int dir, std::int64_t now, Ring& ring, bool initial);
    bool publish(std::int64_t now, Ring& ring);
};
}
