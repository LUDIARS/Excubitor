// Domain: intrusion
// One look at this machine every five minutes (src/security-defense/host-observer.ts): files, accounts, SSH sign-ins, names of running
// programs and what the traffic watch saw. It only reads what others collect and notes what it could not see.
#pragma once

#include "monitor/process_snapshot.hpp"
#include "netwatch/list_view.hpp"
#include "security_defense/inventory.hpp"

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::security_defense {

struct HostSources {
    std::function<FileInventory()> files;
    std::function<HostObservation(long long since)> host;
    /** Null when there is no fresh list. */
    std::function<monitor::ProcessSnapshotPtr()> processes;
    /** nullopt when nothing watches the traffic. */
    std::function<std::optional<netwatch::NetwatchSnapshot>()> network;
};

class HostObserver {
public:
    HostObserver(DefenseStore& store, Baseline& baseline, HostSources sources, long long now);
    /** Throws when something cannot be stored. */
    void sample(long long now);

private:
    struct Failures {
        int count = 0;
        long long at = 0;
    };
    void sign_in(const AuthSignal& signal);
    void look_at_processes(long long now);
    void look_at_network(long long now);
    void note_destination(long long now, const netwatch::AssessedDestination& found, long long packets);

    DefenseStore& store_;
    Baseline& baseline_;
    HostSources sources_;
    long long last_host_;
    std::map<std::string, Failures> failures_;
};

/** The name as it may be kept: other characters become "_", 64 at most. */
std::string safe_name(const std::string& text);

} // namespace excubitor::security_defense
