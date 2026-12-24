// Domain: terminal-connections
// What the terminal page signs in with (src/terminal/credentials.ts, credential-store.ts, legacy-credentials.ts): a Vault document
// of its own in <vault>/terminal-credentials with its own key, so no service can be bound to these values. The names are
// TERMINAL_<id without '-'>_{USERNAME,PASSWORD,PRIVATE_KEY,PASSPHRASE}.
#pragma once

#include "terminal/profiles.hpp"
#include "vault/vault.hpp"

#include <map>

namespace excubitor::terminal {

/** The given ones only; an empty passphrase clears it. */
struct Credentials {
    std::optional<std::string> username;
    std::optional<std::string> password;
    std::optional<std::string> private_key;
    std::optional<std::string> passphrase;
};

/** CredentialsSchema */
std::optional<Credentials> parse_credentials(const Json& value);

void save_credentials(vault::SharedVault& store, const std::string& id, const Credentials& given, long long now_ms);
void remove_credentials(vault::SharedVault& store, const std::string& id);
/** What the profile's way to sign in needs, nothing else. Throws TerminalError. */
Credentials resolve_credentials(vault::SharedVault& store, const Profile& profile);
/** Copies the values an older version kept in the environment Vault; they stay there. {"imported":n,"preserved":n} */
Json import_legacy_credentials(vault::SharedVault& store, vault::SharedVault& environment, const std::string& id, long long now_ms);

} // namespace excubitor::terminal
