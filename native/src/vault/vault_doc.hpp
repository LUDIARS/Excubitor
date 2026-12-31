// Domain: secrets
// vault.json as src/vault/vault-store.ts reads it (VaultDocSchema + normalizeVaultEntry).
// Values stay sealed here; vault.cpp opens them. Read-only: the native code never writes it.
#pragma once

#include <lapilli/json.hpp>

#include <optional>
#include <stdexcept>
#include <string>

namespace excubitor::vault {

using Json = lapilli::Json;

class VaultDocError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/**
 * The validated document. Shapes follow the schema's output:
 *   entries:  { name: {sealed: {iv, tag, ct}, updated_at, visibility} }   (visibility normalized)
 *   bindings / overrides: { code: [name, ...] }
 *   source_peer_id: string or null
 *   cache:    { code: {env: {name: sealed}, fetched_at, visibility: {...}} }
 */
struct VaultDoc {
    Json entries = Json::object();
    Json bindings = Json::object();
    Json overrides = Json::object();
    std::optional<std::string> source_peer_id;
    Json cache = Json::object();
};

/** readVault(path): an empty document when the file does not exist. Throws VaultDocError. */
VaultDoc read_vault(const std::string& path);

/** Parses and validates the JSON text of vault.json. Throws VaultDocError. */
VaultDoc parse_vault(std::string_view text);

} // namespace excubitor::vault
