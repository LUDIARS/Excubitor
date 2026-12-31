// Domain: secrets
// src/vault/vault.ts: the encrypted environment variables, which service uses which (the shared Vault plus
// at most one project Vault), the site overrides and the source peer. Values are opened with the DEK in
// vault.key(.dpapi); a project document authenticates its values with
// AAD = JSON.stringify(["project", <id>, <name>]).
#pragma once
#include <set>

#include "vault/vault_doc.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace excubitor::vault {

struct ServiceVaultEnv {
    /** name -> value, in binding order. */
    Json env = Json::object();
    /** Bound names without a stored value. */
    std::vector<std::string> missing;
    /** name -> "secret" / "shared", as env. */
    Json visibility = Json::object();
};

/** What a bound name would give a start. Never carries a value. */
enum class BoundState : std::uint8_t {
    usable,
    /** Stored, but empty, blank or holding a NUL: it does not satisfy a required name. */
    blank,
    unregistered,
    undecryptable,
    /** Stored, but the Vault key could not be read. */
    locked,
};

struct BoundName {
    std::string name;
    BoundState state = BoundState::unregistered;
    /** "shared", "project" or "override". */
    std::string source;
};

struct BindingInspection {
    /** The local bindings when there are any, else the site overrides, in binding order. */
    std::vector<BoundName> names;
    /** Bound here (shared or project), so a start never asks the source peer. */
    bool local = false;
    bool has_peer = false;
    /** Bound to more than one project Vault; a start refuses that. */
    bool ambiguous = false;
};

/** The values a site PC last received from the head office for one service. */
struct CachedEnv {
    Json env = Json::object();
    long long fetched_at = 0;
};

/** A change the Vault refuses; `code` is what the API answers. */
class VaultError : public std::runtime_error {
public:
    VaultError(std::string error_code, const std::string& message) : std::runtime_error(message), code(std::move(error_code)) {}
    const std::string code;
};

/** Loads the DEK once and shares it with the project Vaults. */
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
    /** Makes the key when there is none yet. Throws secrets::KeyStoreError. */
    const std::string& get_or_create();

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
    /**
     * The state of every name bound to `code`, resolved as env_for / override_env_for resolve them.
     * Read-only: no lock, no peer, no cache write; an opened value is wiped at once.
     * Throws VaultDocError / std::runtime_error when a Vault document cannot be read.
     */
    BindingInspection inspect(const std::string& code) const;
    /** Authenticate the stored entries and peer caches without returning values. */
    void verify_encryption() const;
    /** valuesOf(names): the stored ones of these, bound to a service or not. */
    Json values_of(const std::vector<std::string>& names);

    /** status(): the names, dates, classes and bindings, never a value. */
    Json status();
    /** The shared (not secret) entries with their values, or the one called `name`: [{name, value, updated_at}]. */
    Json shared_entries(const std::optional<std::string>& name = std::nullopt);

    // What changes the Vault. A refused change throws VaultError.
    /** `visibility` is "secret" or "shared"; an entry of the other class keeps its name. */
    void set_entry(const std::string& name, const std::string& value, const std::string& visibility, long long now_ms);
    struct Imported {
        std::vector<std::string> imported;
        std::vector<std::string> unchanged;
        std::vector<std::string> conflicts;
    };
    /** importEntries: adds the secret entries that are not there yet; one that is there keeps its value. */
    Imported import_entries(const Json& values, long long now_ms);
    /** The class it had; nullopt when there is no such entry. */
    std::optional<std::string> set_visibility(const std::string& name, const std::string& visibility, long long now_ms);
    bool delete_entry(const std::string& name);
    /** False for a secret entry too. */
    bool delete_shared_entry(const std::string& name);
    void set_bindings(const std::string& code, const std::vector<std::string>& names);
    void set_overrides(const std::string& code, const std::vector<std::string>& names);
    void set_source_peer(const std::optional<std::string>& peer_id);

    /** cacheEnv: keeps what the head office sent; its values are sealed under the service's name. */
    void cache_env(const std::string& code, const Json& env, const Json& visibility, long long now_ms);
    /** Throws when the values cannot be opened. */
    std::optional<CachedEnv> cached_env(const std::string& code);
    void drop_cached_env(const std::string& code);

    void register_project(const std::string& id, const std::string& name);
    /** The Vault of a registered project. */
    Vault project_vault(const std::string& id) const;
    /** A service has at most one project Vault. */
    void set_project_bindings(const std::string& id, const std::string& code, const std::vector<std::string>& names);

private:
    Vault(std::string dir, std::shared_ptr<DataKey> key, std::string project_id);

    std::optional<ServiceVaultEnv> own_env_for(const std::string& code, const std::set<std::string>& skip = {});
    ServiceVaultEnv open(const VaultDoc& doc, const Json& names, const std::set<std::string>& skip);
    std::string aad(const std::string& name) const;
    VaultDoc read() const;
    void update(const std::function<bool(VaultDoc& doc)>& change) const;
    /** Sets or, without names, removes one name list of `lists`. */
    void set_names(Json VaultDoc::* lists, const std::string& code, const std::vector<std::string>& names) const;
    bool is_bound(const std::string& code) const;
    Vault project(const std::string& id) const;
    std::vector<std::string> project_ids() const;
    /** [{id, name}]; a project has none. */
    Json projects() const;

    std::string dir_;
    std::shared_ptr<DataKey> key_;
    std::optional<std::string> project_id_;
};

/**
 * The Vault of this process, one thread at a time.
 * Thread-safety: thread-safe (one caller at a time). Reentrancy: `work` runs with the lock held and must not call with() of the same object.
 */
class SharedVault {
public:
    explicit SharedVault(std::string dir) : vault_(std::move(dir)) {}
    SharedVault(std::string dir, std::shared_ptr<DataKey> key) : vault_(std::move(dir), std::move(key)) {}
    template <typename Work>
    auto with(Work&& work) {
        std::lock_guard lock(mutex_);
        return work(vault_);
    }

private:
    std::mutex mutex_;
    Vault vault_;
};

/** openValue(key, aad, sealed); throws std::runtime_error when it does not authenticate. */
std::string open_value(const std::string& key, const std::string& aad, const Json& sealed);
/** sealValue: {iv, tag, ct} with a new IV. */
Json seal_value(const std::string& key, const std::string& aad, const std::string& value);

} // namespace excubitor::vault
