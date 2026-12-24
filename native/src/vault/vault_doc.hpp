// Domain: secrets
// vault.json as src/vault/vault-store.ts reads it (VaultDocSchema + normalizeVaultEntry).
// and writes it. Values stay sealed here; vault.cpp seals and opens them.
#pragma once

#include <lapilli/json.hpp>

#include <functional>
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

/**
 * Reads vault.json, lets `change` alter it (false: nothing to write) and puts the new file in its place, as
 * readable JSON. The Node backend writes the same file: when it did so meanwhile, the change is made again on
 * what it wrote. Throws VaultDocError and what `change` throws.
 */
void update_vault(const std::string& path, const std::function<bool(VaultDoc& doc)>& change);

/** Parses and validates the JSON text of vault.json. Throws VaultDocError. */
VaultDoc parse_vault(std::string_view text);

} // namespace excubitor::vault
