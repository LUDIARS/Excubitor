// Domain: intrusion
// @spec Security defense and daily reporting
// What this machine looks like (files, accounts, tasks) against what a person approved (src/security-defense/baseline.ts). A look
// only ever makes a candidate; nothing but an approval changes what is trusted.
#pragma once

#include "security_defense/store.hpp"

#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::security_defense {

struct Fingerprint {
    /** A hash instead of the path, or a fixed name. */
    std::string asset;
    std::string hash;
    /** Shown to the person who approves, never in a report. */
    std::optional<std::string> path;
};

/** Thread-safety: thread-safe (mutex_ guards candidate_, DefenseStore its own rows). Reentrancy: calls nothing back. */
class Baseline {
public:
    explicit Baseline(DefenseStore& store) : store_(store) {}

    /** Notes what differs from the approved state. An incomplete look says nothing about what is gone. */
    void observe(std::vector<Fingerprint> entries, bool complete, long long at);
    /** {approved, candidate: {digest, complete, at} or null, entries} */
    [[nodiscard]] Json status();
    /** {entries, complete, at, digest} or null */
    [[nodiscard]] Json candidate() const;
    /** Only a complete candidate, by its digest, within ten minutes of the look. */
    bool approve(const std::string& digest, const std::string& note, long long now);

private:
    DefenseStore& store_;
    mutable std::mutex mutex_;
    Json candidate_;
};

} // namespace excubitor::security_defense
