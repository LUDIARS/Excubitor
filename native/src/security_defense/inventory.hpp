// Domain: intrusion
// What is looked at on this machine (src/security-defense/file-inventory.ts, native-observation.ts, windows-inventory.ts): a fixed list of
// small files and folders, and what the OS says about accounts, scheduled tasks and sign-ins over SSH. Only fingerprints leave
// this file; no link is followed and no content kept.
#pragma once

#include "common/env.hpp"
#include "process/exec_capture.hpp"
#include "security_defense/baseline.hpp"

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::security_defense {

struct FileInventory {
    std::vector<Fingerprint> entries;
    /** What could not be read, or was too much. */
    int errors = 0;
};
FileInventory file_inventory(const Json& catalog, const std::vector<std::string>& watch_paths, const std::string& root, const env::Reader& env);

struct AuthSignal {
    long long at = 0;
    /** ssh_failure or ssh_success */
    std::string kind;
    /** A hash of the name and the address. */
    std::string actor;
};
/** Only sshd's own words about a sign-in. */
std::optional<AuthSignal> parse_ssh_message(const std::string& message, long long at);

struct HostObservation {
    /** healthy, unsupported or failed */
    std::string state = "unsupported";
    std::string inventory_state = "unsupported";
    std::vector<AuthSignal> auth;
    std::vector<Fingerprint> entries;
};
/** One fixed, read-only command; its stdout, or nullopt when it failed or complained. */
using RunCollector = std::function<std::optional<std::string>(const std::string& program, const std::vector<std::string>& args)>;
RunCollector real_collector(const env::Reader& env, const std::string& root, const std::atomic<bool>& cancel);

/** journalctl's lines since `since`; nullopt when they cannot be read. */
std::optional<std::vector<AuthSignal>> read_journal(const std::string& text, long long since);
/** The accounts, tasks and autoruns of the PowerShell command's answer. Throws. */
std::vector<Fingerprint> read_windows_inventory(const std::string& text);
/** The OpenSSH events of the PowerShell command's answer. Throws. */
std::vector<AuthSignal> read_windows_events(const std::string& text, long long since);

HostObservation observe_host(long long since, const RunCollector& run);

} // namespace excubitor::security_defense
