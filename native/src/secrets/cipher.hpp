// Domain: secrets
// The two ciphers the Node version stores data with (OpenSSL, as node:crypto uses):
//   - scrypt(password, salt, 32) with Node's defaults (N=16384, r=8, p=1): the config.enc key.
//   - AES-256-GCM open with AAD: config.enc (no AAD) and every Vault value (AAD = the name).
// Only opening is ported; the native code never writes these files yet.
#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace excubitor::secrets {

/** crypto.scryptSync(password, salt, 32). Throws std::runtime_error when OpenSSL fails. */
std::string scrypt_key(std::string_view password, std::string_view salt);

/**
 * AES-256-GCM decryption with authentication. nullopt when the key, IV, AAD, tag or ciphertext do
 * not authenticate (Node's "Unsupported state or unable to authenticate data").
 */
std::optional<std::string> aes_256_gcm_open(std::string_view key, std::string_view iv, std::string_view aad,
                                            std::string_view ciphertext, std::string_view tag);

/** The same seal, for tests and fixtures (fixed IV supplied by the caller). */
std::string aes_256_gcm_seal(std::string_view key, std::string_view iv, std::string_view aad,
                             std::string_view plaintext, std::string& tag_out);

} // namespace excubitor::secrets
