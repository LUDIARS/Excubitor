// Domain: secrets
#include "common/runtime_env.hpp"
#include "vault/vault.hpp"

#include "common/js_object.hpp"
#include "common/node_base64.hpp"
#include "common/node_path.hpp"
#include "secrets/cipher.hpp"
#include "secrets/key_store.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <stdexcept>

namespace excubitor::vault {

namespace {

constexpr std::size_t kDekBytes = 32;
constexpr std::size_t kMaxInventoryBytes = 4u << 20;

bool contains(const std::vector<std::string>& names, const std::string& name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

/** vault-projects.json (InventorySchema): the registered project ids. */
std::vector<std::string> read_project_ids(const std::string& root) {
    const std::string file = node_path::join(root, "vault-projects.json");
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(file), kMaxInventoryBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) return {};
    if (read.status != lapilli::fs::ReadStatus::ok) throw std::runtime_error("vault-projects.json unreadable");
    const auto doc = lapilli::json::try_parse(lapilli::text::sanitize_utf8(read.bytes));
    auto bad = [] { return std::runtime_error("invalid vault-projects.json"); };
    if (!doc || !doc->is_object()) throw bad();
    const auto version = doc->find("version");
    const auto projects = doc->find("projects");
    if (version == doc->end() || !version->is_number() || lapilli::json::js_number_value(*version) != 1.0) throw bad();
    if (projects == doc->end() || !projects->is_array()) throw bad();
    std::vector<std::string> ids;
    for (const Json& project : *projects) {
        if (!project.is_object()) throw bad();
        for (const char* field : {"id", "name"}) {
            const auto value = project.find(field);
            if (value == project.end() || !value->is_string()) throw bad();
            const std::size_t length = lapilli::text::js_length(value->get_ref<const std::string&>());
            if (length < 1 || length > 128) throw bad();
        }
        ids.push_back(project["id"].get<std::string>());
    }
    return ids;
}

} // namespace

DataKey::DataKey(std::string dir) : dir_(std::move(dir)) {}

std::shared_ptr<DataKey> DataKey::with_key(std::string key) {
    auto data_key = std::make_shared<DataKey>(std::string());
    data_key->key_ = std::move(key);
    return data_key;
}

DataKey::~DataKey() {
    if (key_) lapilli::crypto::cleanse(*key_);
}

const std::string& DataKey::get() {
    if (key_) return *key_;
    const secrets::KeyLocation location = secrets::key_location(dir_, "vault.key");
    std::optional<std::string> key = secrets::load_stored_key(location);
    if (!key) throw std::runtime_error("vault key is missing: " + location.path);
    if (key->size() != kDekBytes) throw std::runtime_error("vault key has an unexpected length");
    key_ = std::move(key);
    return *key_;
}

std::string open_value(const std::string& key, const std::string& aad, const Json& sealed) {
    std::optional<std::string> plain;
    try {
        plain = secrets::aes_256_gcm_open(key, node_base64::decode(sealed["iv"].get<std::string>()), aad,
                                          node_base64::decode(sealed["ct"].get<std::string>()),
                                          node_base64::decode(sealed["tag"].get<std::string>()));
    } catch (const std::invalid_argument&) {
        throw std::runtime_error("Invalid initialization vector");
    }
    if (!plain) throw std::runtime_error("Unsupported state or unable to authenticate data");
    return lapilli::text::sanitize_utf8(*plain);
}

Vault::Vault(std::string dir) : dir_(std::move(dir)), key_(std::make_shared<DataKey>(dir_)) {}

Vault::Vault(std::string dir, std::shared_ptr<DataKey> key) : dir_(std::move(dir)), key_(std::move(key)) {}

Vault::Vault(std::string dir, std::shared_ptr<DataKey> key, std::string project_id)
    : dir_(std::move(dir)), key_(std::move(key)), project_id_(std::move(project_id)) {}

VaultDoc Vault::read() const { return read_vault(node_path::join(dir_, "vault.json")); }

std::string Vault::aad(const std::string& name) const {
    if (!project_id_) return name;
    return lapilli::json::stringify(Json::array({"project", *project_id_, name}));
}

std::vector<std::string> Vault::project_ids() const { return project_id_ ? std::vector<std::string>{} : read_project_ids(dir_); }

Vault Vault::project(const std::string& id) const {
    const std::string directory = node_path::join(node_path::join(dir_, "vault-projects"), lapilli::crypto::sha256_hex(id));
    return Vault(directory, key_, id);
}

void Vault::verify_encryption() const {
    const auto doc=read();
    auto verify=[&](const std::string& context,const Json& sealed) {
        auto value=open_value(key_->get(),context,sealed);
        lapilli::crypto::cleanse(value);
    };
    for (const auto& [name,entry]:doc.entries.items()) verify(aad(name),entry.at("sealed"));
    for (const auto& [code,record]:doc.cache.items())
        for (const auto& [name,sealed]:record.at("env").items())
            verify("cache:"+code+":"+name,sealed);
    for (const auto& id:project_ids()) project(id).verify_encryption();
}

ServiceVaultEnv Vault::open(const VaultDoc& doc, const Json& names, const std::set<std::string>& skip) {
    ServiceVaultEnv out;
    for (const Json& item : names) {
        const std::string& name = item.get_ref<const std::string&>();
        if (skip.contains(name) || runtime_env::reserved(name)) continue;
        const auto entry = doc.entries.find(name);
        if (entry == doc.entries.end()) {
            out.missing.push_back(name);
            continue;
        }
        out.env[name] = open_value(key_->get(), aad(name), (*entry)["sealed"]);
    }
    return out;
}

std::optional<ServiceVaultEnv> Vault::own_env_for(const std::string& code, const std::set<std::string>& skip) {
    const VaultDoc doc = read();
    const auto names = doc.bindings.find(code);
    if (names == doc.bindings.end() || names->empty()) return std::nullopt;
    return open(doc, *names, skip);
}

std::optional<ServiceVaultEnv> Vault::override_env_for(const std::string& code, const std::set<std::string>& skip) {
    const VaultDoc doc = read();
    const auto names = doc.overrides.find(code);
    if (names == doc.overrides.end() || names->empty()) return std::nullopt;
    return open(doc, *names, skip);
}

std::optional<std::string> Vault::source_peer_id() { return read().source_peer_id; }

std::optional<ServiceVaultEnv> Vault::env_for(const std::string& code, const std::set<std::string>& skip) {
    std::optional<ServiceVaultEnv> shared = own_env_for(code, skip);
    std::vector<std::string> bound;
    for (const std::string& id : project_ids()) {
        const VaultDoc doc = project(id).read();
        const auto names = doc.bindings.find(code);
        if (names != doc.bindings.end() && !names->empty()) bound.push_back(id);
    }
    if (bound.size() > 1) throw std::runtime_error("service " + code + " is bound to multiple project Vaults");
    std::optional<ServiceVaultEnv> own_project;
    if (!bound.empty()) own_project = project(bound.front()).own_env_for(code, skip);
    if (!own_project) return shared;

    // A missing project value must not silently fall back to a shared credential.
    ServiceVaultEnv merged;
    if (shared) merged.env = shared->env;
    for (const auto& [name, value] : own_project->env.items()) merged.env[name] = value;
    for (const std::string& name : own_project->missing) merged.env.erase(name);
    if (shared) {
        for (const std::string& name : shared->missing) {
            if (!own_project->env.contains(name) && !contains(merged.missing, name)) merged.missing.push_back(name);
        }
    }
    for (const std::string& name : own_project->missing) {
        if (!contains(merged.missing, name)) merged.missing.push_back(name);
    }
    js::order_keys(merged.env);
    return merged;
}

} // namespace excubitor::vault
