// Domain: secrets
// The keys the Node version keeps beside config.enc (src/vault/keystore.ts,
// src/secrets/master-key-store.ts):
//   Windows: `<name>.dpapi`, base64 of a DPAPI (CurrentUser, no entropy) blob of the key bytes.
//   others:  `<name>`, base64(key) in a 0600 file.
// Reading never creates one. A new key is written with an exclusive create, so of two processes that start
// at the same time one wins and the other reads its key.
#pragma once

#include <optional>
#include <stdexcept>
#include <string>

namespace excubitor::secrets {

enum class KeyStoreKind { dpapi, file };

struct KeyLocation {
    KeyStoreKind kind = KeyStoreKind::file;
    std::string path;
};

class KeyStoreError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** `<dir>/<base>.dpapi` on Windows, `<dir>/<base>` elsewhere (base: "vault.key", "master.key"). */
KeyLocation key_location(const std::string& dir, const std::string& base);

/** The stored key's bytes; nullopt when the file does not exist. Throws KeyStoreError otherwise. */
std::optional<std::string> load_stored_key(const KeyLocation& location);

/** Stores a key; false when one is there already. Throws KeyStoreError. */
bool create_stored_key(const KeyLocation& location, const std::string& key);

/** loadOrCreateMasterKey / loadOrCreateDek: 32 bytes. Throws KeyStoreError, also for a stored key of another length. */
std::string load_or_create_key(const KeyLocation& location);

/** CryptUnprotectData (CurrentUser, no entropy). Throws KeyStoreError("DPAPI Unprotect failed"). */
std::string dpapi_unprotect(const std::string& blob);
/** CryptProtectData (CurrentUser, no entropy), as PowerShell's ProtectedData::Protect. Throws KeyStoreError. */
std::string dpapi_protect(const std::string& plain);

} // namespace excubitor::secrets
