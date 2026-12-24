// Domain: secrets
// The master secret config.enc, remote_peers and the exsa1 tokens are keyed with
// (src/secrets/master-key.ts): EXCUBITOR_MASTER_KEY when set, else base64 of the 32-byte key in
// the master key store. The legacy secret (hostname + user name) only opens old blobs.
#pragma once

#include "common/env.hpp"

#include <optional>
#include <string>
#include <vector>

namespace excubitor::secrets {

class MasterKeys {
public:
    explicit MasterKeys(const env::Reader& env);

    /** masterSecret(). Throws KeyStoreError when the key is missing or unreadable (never creates it). */
    const std::string& current();
    /** legacyMasterSecrets(): empty when EXCUBITOR_MASTER_KEY is set. */
    std::vector<std::string> legacy() const;

private:
    const env::Reader& env_;
    std::optional<std::string> cached_;
};

/** Makes the master key when there is none (unless EXCUBITOR_MASTER_KEY is set). Throws KeyStoreError. */
void ensure_master_key(const env::Reader& env);

/** os.hostname() and os.userInfo().username. */
std::string host_name();
std::string user_name();

} // namespace excubitor::secrets
