// Domain: federation
#include "federation/peer_store.hpp"

#include "common/json_fields.hpp"
#include "secrets/encrypted_blob.hpp"
#include "secrets/master_key.hpp"

#include <lapilli/text.hpp>

namespace excubitor::federation {
namespace {

std::string hint(const std::string& secret) {
    const auto length = static_cast<long long>(lapilli::text::js_length(secret));
    return length <= 4 ? "****" : "…" + lapilli::text::js_slice(secret, length - 4, length);
}

std::string without_trailing_slashes(std::string url) {
    while (!url.empty() && url.back() == '/') url.pop_back();
    return url;
}

db::Value bound(const std::optional<std::string>& value) { return value ? db::Value(*value) : db::Value(); }

std::optional<long long> integer(const Json& row, const char* key) {
    const auto value = fields::number(row, key);
    return value ? std::optional(static_cast<long long>(*value)) : std::nullopt;
}

} // namespace

Json RemotePeer::view() const {
    Json out = Json::object();
    out["id"] = id;
    out["name"] = name;
    out["base_url"] = base_url;
    out["token_hint"] = hint(token);
    out["cf_access_id"] = fields::or_null(cf_access_id);
    out["cf_secret_hint"] = cf_access_secret && !cf_access_secret->empty() ? Json(hint(*cf_access_secret)) : Json(nullptr);
    out["enabled"] = enabled;
    out["last_ok_at"] = fields::or_null(last_ok_at);
    out["last_error"] = fields::or_null(last_error);
    out["created_at"] = created_at;
    out["updated_at"] = updated_at;
    return out;
}

PeerStore::PeerStore(db::SharedDatabase& database, const env::Reader& env) : database_(database), env_(env) {}

PeerStore::Opened PeerStore::open_secret(const std::string& stored) const {
    const auto blob = lapilli::json::try_parse(stored);
    if (!blob || !secrets::is_encrypted_blob(*blob)) return {stored, true};  // from before secrets were sealed
    const auto text = [](const std::optional<Json>& value) { return value && value->is_string() ? std::optional(value->get<std::string>()) : std::nullopt; };
    secrets::MasterKeys keys(env_);
    try {
        if (auto value = text(secrets::open_encrypted_blob(*blob, keys.current()))) return {std::move(value), false};
    } catch (const std::exception&) {
        return {};
    }
    for (const auto& legacy : keys.legacy()) {
        if (auto value = text(secrets::open_encrypted_blob(*blob, legacy))) return {std::move(value), true};
    }
    return {};  // another key: never taken for the plain text
}

std::string PeerStore::seal_secret(const std::string& value) const {
    return lapilli::json::stringify(secrets::seal_encrypted_blob(Json(value), secrets::MasterKeys(env_).current()));
}

std::optional<std::string> PeerStore::opened(const std::optional<std::string>& stored) {
    constexpr std::size_t kMaxRemembered = 256;
    if (!stored) return std::nullopt;
    {
        std::lock_guard lock(mutex_);
        if (const auto found = opened_.find(*stored); found != opened_.end()) return found->second;
    }
    auto value = open_secret(*stored).value;
    std::lock_guard lock(mutex_);
    if (opened_.emplace(*stored, value).second) opened_order_.push_back(*stored);
    while (opened_order_.size() > kMaxRemembered) {
        opened_.erase(opened_order_.front());
        opened_order_.pop_front();
    }
    return value;
}

RemotePeer PeerStore::peer_of(const Json& row) {
    RemotePeer peer;
    peer.id = fields::text_or_empty(row, "id");
    peer.name = fields::text_or_empty(row, "name");
    peer.base_url = fields::text_or_empty(row, "base_url");
    peer.token = opened(fields::text(row, "token")).value_or("");
    peer.cf_access_id = fields::text(row, "cf_access_id");
    peer.cf_access_secret = opened(fields::text(row, "cf_access_secret"));
    peer.enabled = integer(row, "enabled") == 1;
    peer.last_ok_at = integer(row, "last_ok_at");
    peer.last_error = fields::text(row, "last_error");
    peer.created_at = integer(row, "created_at").value_or(0);
    peer.updated_at = integer(row, "updated_at").value_or(0);
    return peer;
}

std::vector<RemotePeer> PeerStore::list() {
    const Json rows = database_.with([](db::Database& db) { return db.objects("SELECT * FROM remote_peers ORDER BY name ASC"); });
    std::vector<RemotePeer> peers;
    for (const Json& row : rows) peers.push_back(peer_of(row));
    std::lock_guard lock(mutex_);
    cached_ = peers;
    return peers;
}

std::vector<RemotePeer> PeerStore::cached() const {
    std::lock_guard lock(mutex_);
    return cached_;
}

std::optional<RemotePeer> PeerStore::get(const std::string& id) {
    const Json rows = database_.with([&id](db::Database& db) { return db.objects("SELECT * FROM remote_peers WHERE id = ?1 LIMIT 1", {id}); });
    return rows.empty() ? std::nullopt : std::optional(peer_of(rows[0]));
}

std::vector<PeerIdentity> PeerStore::enabled() {
    const Json rows = database_.with([](db::Database& db) { return db.objects("SELECT id, name FROM remote_peers WHERE enabled = 1 ORDER BY name ASC"); });
    std::vector<PeerIdentity> out;
    for (const Json& row : rows) out.push_back({fields::text_or_empty(row, "id"), fields::text_or_empty(row, "name")});
    return out;
}

namespace {

PeerExists taken(const PeerPatch& given) { return PeerExists("a peer with the address " + without_trailing_slashes(given.base_url.value_or("")) + " exists"); }

} // namespace

RemotePeer PeerStore::create(const std::string& id, const PeerPatch& given) {
    const bool has_secret = given.cf_access_secret && !given.cf_access_secret->empty();
    const std::vector<db::Value> values{
        id,
        given.name.value_or(""),
        without_trailing_slashes(given.base_url.value_or("")),
        seal_secret(given.token.value_or("")),
        bound(given.cf_access_id),
        has_secret ? db::Value(seal_secret(*given.cf_access_secret)) : db::Value(),
        std::int64_t{given.enabled.value_or(true) ? 1 : 0},
    };
    const int added = database_.with([&values](db::Database& db) {
        return db.run("INSERT INTO remote_peers (id, name, base_url, token, cf_access_id, cf_access_secret, enabled) SELECT ?1, ?2, ?3, ?4, ?5, ?6, ?7"
                      " WHERE NOT EXISTS (SELECT 1 FROM remote_peers WHERE base_url = ?3)",
                      values);
    });
    if (added == 0) throw taken(given);
    (void)list();
    return get(id).value();
}

std::optional<RemotePeer> PeerStore::update(const std::string& id, const PeerPatch& patch) {
    if (!get(id)) return std::nullopt;
    db::Value secret;
    if (patch.cf_access_secret) secret = patch.cf_access_secret->empty() ? std::string() : seal_secret(*patch.cf_access_secret);
    const std::vector<db::Value> values{
        id,
        bound(patch.name),
        patch.base_url ? db::Value(without_trailing_slashes(*patch.base_url)) : db::Value(),
        patch.token ? db::Value(seal_secret(*patch.token)) : db::Value(),
        bound(patch.cf_access_id),
        secret,
        patch.enabled ? db::Value(std::int64_t{*patch.enabled ? 1 : 0}) : db::Value(),
    };
    const int changed = database_.with([&values](db::Database& db) {
        return db.run("UPDATE remote_peers SET name = COALESCE(?2, name), base_url = COALESCE(?3, base_url), token = COALESCE(?4, token),"
                      " cf_access_id = COALESCE(?5, cf_access_id),"
                      " cf_access_secret = CASE WHEN ?6 IS NULL THEN cf_access_secret WHEN ?6 = '' THEN NULL ELSE ?6 END,"
                      " enabled = COALESCE(?7, enabled), updated_at = unixepoch() * 1000 WHERE id = ?1"
                      " AND (?3 IS NULL OR base_url = ?3 OR NOT EXISTS (SELECT 1 FROM remote_peers WHERE base_url = ?3))",
                      values);
    });
    if (changed == 0 && get(id)) throw taken(patch);
    {
        std::lock_guard lock(mutex_);
        cached_.clear();  // should reading them again fail, nobody gets in with the old credentials
    }
    (void)list();
    return get(id);
}

bool PeerStore::remove(const std::string& id) {
    const int changed = database_.with([&id](db::Database& db) { return db.run("DELETE FROM remote_peers WHERE id = ?1", {id}); });
    {
        std::lock_guard lock(mutex_);
        cached_.clear();
    }
    (void)list();
    return changed > 0;
}

void PeerStore::mark_result(const std::string& id, bool ok, const std::optional<std::string>& error) {
    database_.with([&](db::Database& db) {
        if (ok) return db.run("UPDATE remote_peers SET last_ok_at = unixepoch() * 1000, last_error = NULL, updated_at = unixepoch() * 1000 WHERE id = ?1", {id});
        return db.run("UPDATE remote_peers SET last_error = ?2, updated_at = unixepoch() * 1000 WHERE id = ?1", {id, bound(error)});
    });
}

PeerStore::Resealed PeerStore::reseal_legacy() {
    Resealed out;
    const Json rows = database_.with([](db::Database& db) { return db.objects("SELECT id, token, cf_access_secret FROM remote_peers"); });
    for (const Json& row : rows) {
        bool changed = false;
        try {
            const auto next = [&](const char* column) -> db::Value {
                const auto stored = fields::text(row, column);
                if (!stored) return {};
                const Opened opened = open_secret(*stored);
                if (!opened.needs_reseal || !opened.value) return *stored;
                changed = true;
                return seal_secret(*opened.value);
            };
            const db::Value token = next("token");
            const db::Value secret = next("cf_access_secret");
            if (!changed) continue;
            database_.with([&](db::Database& db) {
                return db.run("UPDATE remote_peers SET token = ?2, cf_access_secret = ?3 WHERE id = ?1", {fields::text_or_empty(row, "id"), token, secret});
            });
            ++out.resealed;
        } catch (const std::exception&) {
            ++out.failed;
        }
    }
    return out;
}

} // namespace excubitor::federation
