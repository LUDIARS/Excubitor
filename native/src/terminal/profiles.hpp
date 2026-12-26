// Domain: terminal-connections
// @spec Terminal connections
// The servers the terminal page connects to (src/terminal/schema.ts, profile-store.ts, network-policy.ts):
//   terminal-connections.json beside the Vault: {"version":1,"profiles":[...]}, without any credential
//   a password only goes to an address of the LAN or the VPN; outside, a key is needed
#pragma once

#include <lapilli/json.hpp>

#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::terminal {

using lapilli::Json;

/** What the API answers as {"error": <code>}. */
class TerminalError : public std::runtime_error {
public:
    explicit TerminalError(const std::string& code) : std::runtime_error(code) {}
};

struct Target {
    std::string host;
    int port = 22;
    /** "private" or "external" */
    std::string network;
    /** "password" or "key" */
    std::string auth;
};

struct Profile {
    std::string id;
    std::string server_name;
    Target target;
    /** "SHA256:..." of the server's key. */
    std::string host_key;

    [[nodiscard]] Json to_json() const;
};

/** TargetSchema and ProfileSchema; nullopt for what they refuse. */
std::optional<Target> parse_target(const Json& value);
std::optional<Profile> parse_profile(const Json& value);

/** isPrivateAddress: 10/8, 172.16/12, 192.168/16, 100.64/10 or fc00::/7. */
bool is_private_address(const std::string& address);

/** Every address of a name, in the resolver's order; throws or is empty when there is none. */
using Resolver = std::function<std::vector<std::string>(const std::string& host)>;
/** What the system says, in time for the caller, who waits for the connection too. Throws. */
std::vector<std::string> system_addresses(const std::string& host);
inline constexpr std::chrono::seconds kLookUp{5};
/** `resolver`'s answer, or a throw once `limit` is over; it may go on by itself then. */
std::vector<std::string> within(std::chrono::milliseconds limit, const Resolver& resolver, const std::string& host);

/** resolveTerminalAddress: the one address to connect to. Throws TerminalError. */
std::string resolve_address(const Target& target, const Resolver& resolver = system_addresses);

class ProfileStore {
public:
    explicit ProfileStore(std::string path) : path_(std::move(path)) {}
    /** Throws when the file is broken. */
    [[nodiscard]] std::vector<Profile> list() const;
    [[nodiscard]] std::optional<Profile> get(const std::string& id) const;
    void put(const Profile& profile) const;
    void remove(const std::string& id) const;

private:
    void write(const std::vector<Profile>& profiles) const;
    std::string path_;
};

} // namespace excubitor::terminal
