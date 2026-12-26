// Domain: secrets
// The EncryptedBlob of src/secrets/crypto.ts: {v: 1, salt, iv, tag, data}, all base64;
// key = scrypt(master secret, salt, 32), AES-256-GCM over JSON.stringify(value).
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <string>

namespace excubitor::secrets {

using Json = lapilli::Json;

/** isEncryptedBlob(x): v === 1 and string salt / data. */
bool is_encrypted_blob(const Json& value);

/** decryptJson(blob, secret) with JSON.parse's key order; nullopt when it does not open. */
std::optional<Json> open_encrypted_blob(const Json& blob, const std::string& master_secret);

/** encryptJson: a new salt and IV each time. */
Json seal_encrypted_blob(const Json& value, const std::string& master_secret);

/** encryptJson with caller-chosen salt and IV (tests and fixtures). */
Json seal_encrypted_blob(const Json& value, const std::string& master_secret, const std::string& salt,
                         const std::string& iv);

} // namespace excubitor::secrets
