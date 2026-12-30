// Read side of src/vault/vault.ts: the values bound to a service (shared Vault plus at most one
// project Vault), the site overrides and the source peer. Values are opened with the DEK in
// vault.key(.dpapi); a project document authenticates its values with
// AAD = JSON.stringify(["project", <id>, <name>]).
#pragma once
#include <set>

#include "vault/vault_doc.hpp"

#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::vault {

struct ServiceVaultEnv {
    /** name -> value, in binding order. */
    Json env = Json::object();
    /** Bound names without a stored value. */
    std::vector<std::string> missing;
};

/** Loads the DEK once and shares it with the project Vaults. Never creates a key. */
class DataKey {
public:
    explicit DataKey(std::string dir);
    /** A key held in memory (tests, fixtures). */
    static std::shared_ptr<DataKey> with_key(std::string key);
    ~DataKey();
    DataKey(const DataKey&) = delete;
    DataKey& operator=(const DataKey&) = delete;
    /** Throws std::runtime_error when the key is missing, unreadable or not 32 bytes. */
    const std::string& get();

private:
    std::string dir_;
    std::optional<std::string> key_;
};

class Vault {
    friend class PeerCache;
public:
    /** The shared Vault in `dir`. */
    explicit Vault(std::string dir);
    /** The shared Vault in `dir` opened with a given key source. */
    Vault(std::string dir, std::shared_ptr<DataKey> key);

    /** envFor(code): shared bindings merged with the single project Vault bound to the code. */
    std::optional<ServiceVaultEnv> env_for(const std::string& code, const std::set<std::string>& skip = {});
    /** overrideEnvFor(code). */
    std::optional<ServiceVaultEnv> override_env_for(const std::string& code, const std::set<std::string>& skip = {});
    std::optional<std::string> source_peer_id();
    /** Authenticate the stored entries and peer caches without returning values. */
    void verify_encryption() const;

private:
    Vault(std::string dir, std::shared_ptr<DataKey> key, std::string project_id);

    std::optional<ServiceVaultEnv> own_env_for(const std::string& code, const std::set<std::string>& skip = {});
    ServiceVaultEnv open(const VaultDoc& doc, const Json& names, const std::set<std::string>& skip);
    std::string aad(const std::string& name) const;
    VaultDoc read() const;
    Vault project(const std::string& id) const;
    std::vector<std::string> project_ids() const;

    std::string dir_;
    std::shared_ptr<DataKey> key_;
    std::optional<std::string> project_id_;
};

/** openValue(key, aad, sealed); throws std::runtime_error when it does not authenticate. */
std::string open_value(const std::string& key, const std::string& aad, const Json& sealed);

} // namespace excubitor::vault
