// Domain: secrets
#include "common/runtime_env.hpp"
#include "vault/vault.hpp"

#include "common/js_object.hpp"
#include "common/node_base64.hpp"
#include "common/node_path.hpp"
#include "common/private_file.hpp"
#include "secrets/cipher.hpp"
#include "secrets/key_store.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <set>
#include <stdexcept>

namespace excubitor::vault {

namespace {

constexpr std::size_t kDekBytes = 32;
constexpr std::size_t kMaxInventoryBytes = 4u << 20;

bool contains(const std::vector<std::string>& names, const std::string& name) {
    return std::find(names.begin(), names.end(), name) != names.end();
}

std::string projects_file(const std::string& root) { return node_path::join(root, "vault-projects.json"); }

/** vault-projects.json (InventorySchema): the registered projects, [{id, name}]. */
Json read_projects(const std::string& root) {
    const std::string file = projects_file(root);
    const auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(file), kMaxInventoryBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) return Json::array();
    if (read.status != lapilli::fs::ReadStatus::ok) throw std::runtime_error("vault-projects.json unreadable");
    const auto doc = lapilli::json::try_parse(lapilli::text::sanitize_utf8(read.bytes));
    auto bad = [] { return std::runtime_error("invalid vault-projects.json"); };
    if (!doc || !doc->is_object()) throw bad();
    const auto version = doc->find("version");
    const auto projects = doc->find("projects");
    if (version == doc->end() || !version->is_number() || lapilli::json::js_number_value(*version) != 1.0) throw bad();
    if (projects == doc->end() || !projects->is_array()) throw bad();
    Json out = Json::array();
    for (const Json& project : *projects) {
        if (!project.is_object()) throw bad();
        for (const char* field : {"id", "name"}) {
            const auto value = project.find(field);
            if (value == project.end() || !value->is_string()) throw bad();
            const std::size_t length = lapilli::text::js_length(value->get_ref<const std::string&>());
            if (length < 1 || length > 128) throw bad();
        }
        out.push_back(Json{{"id", project["id"]}, {"name", project["name"]}});
    }
    return out;
}

bool is_name_char(char c, bool first) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (!first && c >= '0' && c <= '9');
}

/** ENV_NAME_PATTERN */
void check_name(const std::string& name) {
    bool ok = !name.empty() && name.size() <= 128 && name != "__proto__";
    for (std::size_t i = 0; ok && i < name.size(); ++i) ok = is_name_char(name[i], i == 0);
    if (!ok) throw VaultError("invalid_name", "invalid environment variable name: " + name);
}

/** SERVICE_CODE_PATTERN */
void check_service(const std::string& code) {
    bool ok = !code.empty() && code.size() <= 128 && (is_name_char(code[0], false) && code[0] != '_');
    for (std::size_t i = 1; ok && i < code.size(); ++i) ok = is_name_char(code[i], false) || code[i] == '.' || code[i] == '-';
    if (!ok) throw VaultError("invalid_service", "invalid service code");
}

/** An entry keeps its class until someone changes the class itself. */
void check_class(const VaultDoc& doc, const std::string& name, const std::string& visibility) {
    const auto entry = doc.entries.find(name);
    if (entry == doc.entries.end() || (*entry)["visibility"] == visibility) return;
    if (visibility == "shared") throw VaultError("secret_entry_exists", "a secret entry already uses this name");
    throw VaultError("shared_entry_exists", "a shared entry already uses this name");
}

/** {code: [{name, present}]} */
Json with_presence(const VaultDoc& doc, const Json& lists) {
    Json out = Json::object();
    for (const auto& [code, names] : lists.items()) {
        Json view = Json::array();
        for (const Json& name : names) view.push_back(Json{{"name", name}, {"present", doc.entries.contains(name.get_ref<const std::string&>())}});
        out[code] = std::move(view);
    }
    return out;
}

/** The services that bind or override `name`, sorted. */
std::set<std::string, lapilli::text::JsLess> used_by(const VaultDoc& doc, const std::string& name) {
    std::set<std::string, lapilli::text::JsLess> out;
    for (const Json* lists : {&doc.bindings, &doc.overrides}) {
        for (const auto& [code, names] : lists->items()) {
            if (std::find(names.begin(), names.end(), Json(name)) != names.end()) out.insert(code);
        }
    }
    return out;
}

/** Bound to the service, so that it can never be taken for the node's own value of that name. */
std::string cache_aad(const std::string& code, const std::string& name) { return "cache:" + code + ":" + name; }

/** Sorts [{<key>: text, ...}] the way localeCompare does. */
void sort_by(Json& items, const char* key) {
    std::stable_sort(items.begin(), items.end(), [key](const Json& a, const Json& b) {
        return js::locale_compare(a[key].get_ref<const std::string&>(), b[key].get_ref<const std::string&>()) < 0;
    });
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

const std::string& DataKey::get_or_create() {
    if (!key_) key_ = secrets::load_or_create_key(secrets::key_location(dir_, "vault.key"));
    return *key_;
}

Json seal_value(const std::string& key, const std::string& aad, const std::string& value) {
    constexpr std::size_t kIvBytes = 12;
    const std::string iv = lapilli::crypto::random_bytes(kIvBytes);
    std::string tag;
    const std::string sealed = secrets::aes_256_gcm_seal(key, iv, aad, value, tag);
    using lapilli::crypto::base64_encode;
    return Json{{"iv", base64_encode(iv)}, {"tag", base64_encode(tag)}, {"ct", base64_encode(sealed)}};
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

Json Vault::projects() const { return project_id_ ? Json::array() : read_projects(dir_); }

std::vector<std::string> Vault::project_ids() const {
    std::vector<std::string> out;
    for (const Json& item : projects()) out.push_back(item["id"].get<std::string>());
    return out;
}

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
        out.visibility[name] = (*entry)["visibility"];
    }
    return out;
}

std::optional<ServiceVaultEnv> Vault::own_env_for(const std::string& code, const std::set<std::string>& skip) {
    const VaultDoc doc = read();
    const auto names = doc.bindings.find(code);
    if (names == doc.bindings.end() || names->empty()) return std::nullopt;
    return open(doc, *names, skip);
}

Json Vault::values_of(const std::vector<std::string>& names) { return open(read(), Json(names), {}).env; }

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
        if (project(id).is_bound(code)) bound.push_back(id);
    }
    if (bound.size() > 1) throw std::runtime_error("service " + code + " is bound to multiple project Vaults");
    std::optional<ServiceVaultEnv> own_project;
    if (!bound.empty()) own_project = project(bound.front()).own_env_for(code, skip);
    if (!own_project) return shared;

    // A missing project value must not silently fall back to a shared credential.
    ServiceVaultEnv merged;
    if (shared) merged.env = shared->env;
    for (const auto& [name, value] : own_project->env.items()) merged.env[name] = value;
    if (shared) merged.visibility = shared->visibility;
    for (const auto& [name, value] : own_project->visibility.items()) merged.visibility[name] = value;
    for (const std::string& name : own_project->missing) {
        merged.env.erase(name);
        merged.visibility.erase(name);
    }
    if (shared) {
        for (const std::string& name : shared->missing) {
            if (!own_project->env.contains(name) && !contains(merged.missing, name)) merged.missing.push_back(name);
        }
    }
    for (const std::string& name : own_project->missing) {
        if (!contains(merged.missing, name)) merged.missing.push_back(name);
    }
    js::order_keys(merged.env);
    js::order_keys(merged.visibility);
    return merged;
}

bool Vault::is_bound(const std::string& code) const {
    const VaultDoc doc = read();
    const auto names = doc.bindings.find(code);
    return names != doc.bindings.end() && !names->empty();
}

Json Vault::status() {
    const VaultDoc doc = read();
    Json entries = Json::array();
    for (const auto& [name, entry] : doc.entries.items()) {
        entries.push_back(Json{{"name", name}, {"updated_at", entry["updated_at"]}, {"used_by", used_by(doc, name)}, {"visibility", entry["visibility"]}});
    }
    sort_by(entries, "name");
    Json cached = Json::array();
    for (const auto& [code, cache] : doc.cache.items()) cached.push_back(Json{{"code", code}, {"fetched_at", cache["fetched_at"]}});
    sort_by(cached, "code");
    Json project_views = Json::array();
    for (Json view : projects()) {
        Json own = project(view["id"].get<std::string>()).status();
        view["entries"] = std::move(own["entries"]);
        view["bindings"] = std::move(own["bindings"]);
        project_views.push_back(std::move(view));
    }
    Json out = Json::object();
    out["keystore"] = secrets::key_location(dir_, "vault.key").kind == secrets::KeyStoreKind::dpapi ? "dpapi" : "file";
    out["source_peer_id"] = doc.source_peer_id ? Json(*doc.source_peer_id) : Json(nullptr);
    out["entries"] = std::move(entries);
    out["bindings"] = with_presence(doc, doc.bindings);
    out["overrides"] = with_presence(doc, doc.overrides);
    out["cached_services"] = std::move(cached);
    out["projects"] = std::move(project_views);
    return out;
}

Json Vault::shared_entries(const std::optional<std::string>& name) {
    if (name) check_name(*name);
    const VaultDoc doc = read();
    Json out = Json::array();
    for (const auto& [entry_name, entry] : doc.entries.items()) {
        if (entry["visibility"] != "shared" || (name && entry_name != *name)) continue;
        out.push_back(Json{{"name", entry_name}, {"value", open_value(key_->get(), aad(entry_name), entry["sealed"])}, {"updated_at", entry["updated_at"]}});
    }
    sort_by(out, "name");
    return out;
}

void Vault::update(const std::function<bool(VaultDoc& doc)>& change) const { update_vault(node_path::join(dir_, "vault.json"), change); }

void Vault::set_entry(const std::string& name, const std::string& value, const std::string& visibility, long long now_ms) {
    constexpr std::size_t kMaxValueBytes = 64 * 1024;
    check_name(name);
    if (value.size() > kMaxValueBytes) throw VaultError("invalid_value", "value is too large");
    check_class(read(), name, visibility);
    const Json sealed = seal_value(key_->get_or_create(), aad(name), value);
    update([&](VaultDoc& doc) {
        check_class(doc, name, visibility);
        doc.entries[name] = Json{{"sealed", sealed}, {"updated_at", now_ms}, {"visibility", visibility}};
        return true;
    });
}

Vault::Imported Vault::import_entries(const Json& values, long long now_ms) {
    Imported result;
    if (values.empty()) return result;
    std::vector<std::string> names;
    for (const auto& [name, value] : values.items()) names.push_back(name);
    std::sort(names.begin(), names.end(), lapilli::text::JsLess{});
    for (const auto& name : names) check_name(name);
    const std::string key = key_->get_or_create();
    update([&](VaultDoc& doc) {
        result = {};
        for (const auto& name : names) {
            const std::string value = values.at(name).get<std::string>();
            const auto entry = doc.entries.find(name);
            if (entry != doc.entries.end()) {
                (open_value(key, aad(name), entry->at("sealed")) == value ? result.unchanged : result.conflicts).push_back(name);
                continue;
            }
            doc.entries[name] = Json{{"sealed", seal_value(key, aad(name), value)}, {"updated_at", now_ms}, {"visibility", "secret"}};
            result.imported.push_back(name);
        }
        return !result.imported.empty();
    });
    return result;
}

std::optional<std::string> Vault::set_visibility(const std::string& name, const std::string& visibility, long long now_ms) {
    check_name(name);
    std::optional<std::string> previous;
    update([&](VaultDoc& doc) {
        const auto entry = doc.entries.find(name);
        previous = entry == doc.entries.end() ? std::nullopt : std::optional((*entry)["visibility"].get<std::string>());
        if (!previous || *previous == visibility) return false;
        (*entry)["visibility"] = visibility;
        (*entry)["updated_at"] = now_ms;
        return true;
    });
    return previous;
}

bool Vault::delete_entry(const std::string& name) {
    bool found = false;
    update([&](VaultDoc& doc) { return found = doc.entries.erase(name) > 0; });
    return found;
}

bool Vault::delete_shared_entry(const std::string& name) {
    check_name(name);
    bool found = false;
    update([&](VaultDoc& doc) {
        const auto entry = doc.entries.find(name);
        found = entry != doc.entries.end() && (*entry)["visibility"] == "shared";
        if (found) doc.entries.erase(entry);
        return found;
    });
    return found;
}

void Vault::set_names(Json VaultDoc::* lists, const std::string& code, const std::vector<std::string>& names) const {
    check_service(code);
    for (const auto& name : names) check_name(name);
    const std::set<std::string, lapilli::text::JsLess> unique(names.begin(), names.end());
    update([&](VaultDoc& doc) {
        if (unique.empty()) (doc.*lists).erase(code);
        else (doc.*lists)[code] = unique;
        return true;
    });
}

void Vault::set_bindings(const std::string& code, const std::vector<std::string>& names) { set_names(&VaultDoc::bindings, code, names); }

void Vault::set_overrides(const std::string& code, const std::vector<std::string>& names) {
    if (project_id_) throw std::logic_error("site overrides belong to the shared Vault");
    set_names(&VaultDoc::overrides, code, names);
}

void Vault::set_source_peer(const std::optional<std::string>& peer_id) {
    update([&](VaultDoc& doc) {
        doc.source_peer_id = peer_id;
        return true;
    });
}

void Vault::cache_env(const std::string& code, const Json& env, const Json& visibility, long long now_ms) {
    Json sealed = Json::object();
    Json classes = Json::object();
    for (const auto& [name, value] : env.items()) {
        sealed[name] = seal_value(key_->get_or_create(), cache_aad(code, name), value.get<std::string>());
        const auto given = visibility.find(name);
        classes[name] = given == visibility.end() ? Json("secret") : *given;
    }
    update([&](VaultDoc& doc) {
        doc.cache[code] = Json{{"env", sealed}, {"fetched_at", now_ms}, {"visibility", classes}};
        return true;
    });
}

std::optional<CachedEnv> Vault::cached_env(const std::string& code) {
    const VaultDoc doc = read();
    const auto cached = doc.cache.find(code);
    if (cached == doc.cache.end()) return std::nullopt;
    CachedEnv out;
    for (const auto& [name, sealed] : (*cached)["env"].items()) out.env[name] = open_value(key_->get(), cache_aad(code, name), sealed);
    out.fetched_at = static_cast<long long>((*cached)["fetched_at"].get<double>());
    return out;
}

void Vault::drop_cached_env(const std::string& code) {
    update([&code](VaultDoc& doc) { return doc.cache.erase(code) > 0; });
}

void Vault::register_project(const std::string& id, const std::string& name) {
    Json list = projects();
    const auto existing = std::find_if(list.begin(), list.end(), [&id](const Json& item) { return item["id"] == id; });
    if (existing == list.end()) list.push_back(Json{{"id", id}, {"name", name}});
    else if ((*existing)["name"] == name) return;
    else (*existing)["name"] = name;
    replace_private_file(projects_file(dir_), lapilli::json::stringify(Json{{"version", 1}, {"projects", list}}));
}

Vault Vault::project_vault(const std::string& id) const {
    const Json list = projects();
    const bool known = std::any_of(list.begin(), list.end(), [&id](const Json& item) { return item["id"] == id; });
    if (!known) throw VaultError("invalid_project", "unknown project Vault");
    return project(id);
}

void Vault::set_project_bindings(const std::string& id, const std::string& code, const std::vector<std::string>& names) {
    Vault target = project_vault(id);
    for (const Json& item : projects()) {
        if (names.empty() || item["id"] == id) continue;
        if (project(item["id"].get<std::string>()).is_bound(code)) {
            throw VaultError("invalid_project", "service is already bound to another project Vault");
        }
    }
    target.set_bindings(code, names);
}

} // namespace excubitor::vault
