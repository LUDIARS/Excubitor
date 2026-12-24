// Domain: terminal-connections
// One SSH connection at a time (src/terminal/transport.ts), over libssh2: what key a server shows, and one command without a
// terminal. No local shell, no agent, and only the way to sign in that the profile names.
#pragma once

#include "terminal/credentials.hpp"

#include <chrono>
#include <functional>

namespace excubitor::terminal {

struct CommandResult {
    std::string out;
    std::string err;
    std::optional<int> exit_code;
    /** "SIGTERM" */
    std::optional<std::string> signal;

    [[nodiscard]] Json to_json() const;
};

/** "SHA256:..." of the key the server at `address` shows; no credential is sent. Throws TerminalError. */
std::string read_host_key(const std::string& address, int port);

/**
 * Runs one command at `address`. The key the server shows has to be the profile's before anything is sent. `connected` is asked
 * at least once a second and ends the command when it says no. Throws TerminalError.
 */
CommandResult run_command(const std::string& address, const Profile& profile, const Credentials& credentials, const std::string& command,
                          std::chrono::milliseconds timeout, const std::function<bool()>& connected);

} // namespace excubitor::terminal
