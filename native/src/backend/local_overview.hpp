// Domain: http-api
#pragma once
#include <chrono>
#include "scanner/health_pass.hpp"

namespace excubitor::backend {
// No reader is installed in production. A missing source is distinct from
// an authoritative pending state for one enabled peer.
struct PeerSnapshot {
    std::string status="pending";
    lapilli::Json payload=nullptr;
};
using PeerReader = std::function<PeerSnapshot(db::Database&,const std::string&)>;
std::optional<lapilli::Json> compose_local_overview(const std::string& path, const std::string& node,
    const lapilli::Json& services, const scanner::Snapshot& health, scanner::Millis now,
    const PeerReader& peers={}, scanner::Millis stale_after=180000);

// Single background owner, immutable catalog. No implicit scheduler or I/O source.
class LocalHealthIntake {
public:
    explicit LocalHealthIntake(lapilli::Json catalog);
    std::optional<std::string> refresh(db::Database& store,const std::string& path,const std::string& node,
                                       const scanner::Sources& sources,const PeerReader& peers={});
private:
    const lapilli::Json catalog_;
    scanner::Millis interval_{},peer_stale_{};
    scanner::HealthPass pass_;
    std::chrono::steady_clock::time_point due_{};
    bool committed_=false;
};

class LocalOverview {
public:
    void configure(const lapilli::Json& catalog);
    std::optional<std::string> generate(const std::string& path, const std::string& node,
                                        const PeerReader& peers={});
private:
    std::mutex mutex_;
    lapilli::Json services_;
    scanner::Millis peer_stale_{180000};
    scanner::Millis interval_{};
    scanner::Snapshot health_;
    std::chrono::steady_clock::time_point due_{};
};
} // namespace excubitor::backend
