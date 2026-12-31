// Domain: secrets
#include "vault/vault_doc.hpp"

#include "common/js_object.hpp"
#include "common/private_file.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>


namespace excubitor::vault {

namespace {

constexpr std::size_t kMaxVaultBytes = 64u << 20;

[[noreturn]] void invalid(const std::string& where) { throw VaultDocError("invalid vault.json: " + where); }

bool is_sealed(const Json& value) {
    if (!value.is_object()) return false;
    for (const char* field : {"iv", "tag", "ct"}) {
        const auto found = value.find(field);
        if (found == value.end() || !found->is_string()) return false;
    }
    return true;
}

Json sealed_output(const Json& value) {
    Json out = Json::object();
    out["iv"] = value["iv"];
    out["tag"] = value["tag"];
    out["ct"] = value["ct"];
    return out;
}

bool is_visibility(const Json& value) { return value.is_string() && (value == "secret" || value == "shared"); }

/** z.record(...).default({}): absent -> {}, otherwise an object. */
const Json* record_or_default(const Json& doc, const char* key) {
    const auto found = doc.find(key);
    if (found == doc.end()) return nullptr;
    if (!found->is_object()) invalid(key);
    return &*found;
}

Json entries_of(const Json& doc) {
    Json out = Json::object();
    const Json* entries = record_or_default(doc, "entries");
    if (entries == nullptr) return out;
    for (const auto& [name, entry] : entries->items()) {
        if (!entry.is_object()) invalid("entries." + name);
        const auto sealed = entry.find("sealed");
        const auto updated = entry.find("updated_at");
        if (sealed == entry.end() || !is_sealed(*sealed)) invalid("entries." + name + ".sealed");
        if (updated == entry.end() || !updated->is_number()) invalid("entries." + name + ".updated_at");
        const auto visibility = entry.find("visibility");
        if (visibility != entry.end() && !is_visibility(*visibility)) invalid("entries." + name + ".visibility");
        const auto secret = entry.find("secret");
        std::string normalized = "secret";
        if (visibility != entry.end()) {
            normalized = visibility->get<std::string>();
        } else if (secret != entry.end() && secret->is_boolean() && !secret->get<bool>()) {
            normalized = "shared";
        }
        Json view = Json::object();
        view["sealed"] = sealed_output(*sealed);
        view["updated_at"] = *updated;
        view["visibility"] = normalized;
        out[name] = std::move(view);
    }
    return out;
}

Json name_lists_of(const Json& doc, const char* key) {
    Json out = Json::object();
    const Json* lists = record_or_default(doc, key);
    if (lists == nullptr) return out;
    for (const auto& [code, names] : lists->items()) {
        if (!names.is_array()) invalid(std::string(key) + "." + code);
        for (const Json& name : names) {
            if (!name.is_string()) invalid(std::string(key) + "." + code);
        }
        out[code] = names;
    }
    return out;
}

Json cache_of(const Json& doc) {
    Json out = Json::object();
    const Json* cache = record_or_default(doc, "cache");
    if (cache == nullptr) return out;
    for (const auto& [code, entry] : cache->items()) {
        const std::string where = "cache." + code;
        if (!entry.is_object()) invalid(where);
        const auto env = entry.find("env");
        const auto fetched = entry.find("fetched_at");
        if (env == entry.end() || !env->is_object()) invalid(where + ".env");
        if (fetched == entry.end() || !fetched->is_number()) invalid(where + ".fetched_at");
        Json sealed_env = Json::object();
        for (const auto& [name, sealed] : env->items()) {
            if (!is_sealed(sealed)) invalid(where + ".env." + name);
            sealed_env[name] = sealed_output(sealed);
        }
        Json visibility = Json::object();
        if (const auto found = entry.find("visibility"); found != entry.end()) {
            if (!found->is_object()) invalid(where + ".visibility");
            for (const auto& [name, value] : found->items()) {
                if (!is_visibility(value)) invalid(where + ".visibility." + name);
                visibility[name] = value;
            }
        }
        Json view = Json::object();
        view["env"] = std::move(sealed_env);
        view["fetched_at"] = *fetched;
        view["visibility"] = std::move(visibility);
        out[code] = std::move(view);
    }
    return out;
}

/** The file's bytes; nullopt when it does not exist. */
std::optional<std::string> read_text(const std::string& path) {
    auto read = lapilli::fs::read_file(lapilli::fs::from_utf8(path), kMaxVaultBytes);
    if (read.status == lapilli::fs::ReadStatus::missing) return std::nullopt;
    if (read.status != lapilli::fs::ReadStatus::ok) throw VaultDocError("vault.json unreadable: " + read.error);
    return std::move(read.bytes);
}

/** `before` with the parts of `doc`: what this document does not name (public_settings) stays as it is. */
Json document_of(const VaultDoc& doc, const std::optional<std::string>& before) {
    Json out = before ? lapilli::json::parse(*before) : Json::object();
    out["version"] = 1;
    out["entries"] = doc.entries;
    out["bindings"] = doc.bindings;
    out["overrides"] = doc.overrides;
    out["source_peer_id"] = doc.source_peer_id ? Json(*doc.source_peer_id) : Json(nullptr);
    out["cache"] = doc.cache;
    return out;
}

} // namespace

VaultDoc parse_vault(std::string_view text) {
    auto parsed = lapilli::json::try_parse(lapilli::text::sanitize_utf8(text));
    if (!parsed) throw VaultDocError("vault.json is not JSON");
    js::order_keys(*parsed);
    const Json& doc = *parsed;
    if (!doc.is_object()) invalid("document");
    const auto version = doc.find("version");
    if (version == doc.end() || !version->is_number() || lapilli::json::js_number_value(*version) != 1.0) {
        invalid("version");
    }
    VaultDoc out;
    out.entries = entries_of(doc);
    out.bindings = name_lists_of(doc, "bindings");
    out.overrides = name_lists_of(doc, "overrides");
    if (const auto peer = doc.find("source_peer_id"); peer != doc.end()) {
        if (peer->is_string()) {
            out.source_peer_id = peer->get<std::string>();
        } else if (!peer->is_null()) {
            invalid("source_peer_id");
        }
    }
    out.cache = cache_of(doc);
    return out;
}

VaultDoc read_vault(const std::string& path) {
    const auto text = read_text(path);
    return text ? parse_vault(*text) : VaultDoc{};
}

void update_vault(const std::string& path, const std::function<bool(VaultDoc& doc)>& change) {
    // The supervisor holds the same lock while it writes (vault_inject.cpp).
    const FolderLock lock(path);
    constexpr int kAttempts = 10;
    for (int attempt = 0; attempt < kAttempts; ++attempt) {
        const auto before = read_text(path);
        VaultDoc doc = before ? parse_vault(*before) : VaultDoc{};
        if (!change(doc)) return;
        const std::string text = lapilli::json::stringify(document_of(doc, before), 2);
        if (read_text(path) != before) continue;
        replace_private_file(path, text);
        return;
    }
    throw VaultDocError("vault.json keeps changing");
}

} // namespace excubitor::vault
