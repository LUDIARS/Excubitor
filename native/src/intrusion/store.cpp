// Domain: intrusion
#include "intrusion/store.hpp"

#include "common/json_fields.hpp"
#include "common/private_file.hpp"
#include "db/sqlite.hpp"

#include <initializer_list>
#include <stdexcept>
#include <string_view>

namespace excubitor::intrusion {
namespace {

using lapilli::Json;

std::string required(const Json& value, const char* key) {
    auto text = fields::text(value, key);
    if (!text) throw std::runtime_error(std::string("stored incident: ") + key);
    return *text;
}

std::string one_of(const std::string& text, std::initializer_list<std::string_view> known, const char* key) {
    for (const auto& name : known) {
        if (text == name) return text;
    }
    throw std::runtime_error(std::string("stored incident: ") + key);
}

} // namespace

Json Incident::to_json() const {
    Json out = Json::object();
    out["id"] = id;
    out["site"] = site;
    out["service"] = service;
    out["reason"] = reason;
    out["at"] = at;
    out["containment"] = containment;
    out["notification"] = notification;
    out["notifiedContainment"] = fields::or_null(notified_containment);
    out["persistenceFailed"] = persistence_failed;
    return out;
}

Incident Incident::from_json(const Json& value) {
    Incident out;
    out.id = required(value, "id");
    out.site = required(value, "site");
    out.service = required(value, "service");
    out.reason = required(value, "reason");
    const auto at = fields::number(value, "at");
    if (!at) throw std::runtime_error("stored incident: at");
    out.at = static_cast<long long>(*at);
    out.containment = one_of(required(value, "containment"), {"pending", "confirmed", "failed"}, "containment");
    out.notification = one_of(required(value, "notification"), {"pending", "sent"}, "notification");
    if (fields::member(value, "notifiedContainment") != nullptr) {
        out.notified_containment = one_of(required(value, "notifiedContainment"), {"pending", "confirmed", "failed"}, "notifiedContainment");
    }
    out.persistence_failed = fields::is_true(value, "persistenceFailed");
    return out;
}

IntrusionStore::IntrusionStore(const std::string& path) {
    database_ = std::make_unique<db::SharedDatabase>(create_private_parent(path), true);
    database_->with([](db::Database& database) {
        database.exec("PRAGMA journal_mode = WAL; PRAGMA synchronous = FULL;");
        database.exec("CREATE TABLE IF NOT EXISTS incident (singleton INTEGER PRIMARY KEY CHECK(singleton=1), payload TEXT NOT NULL)");
        database.exec("CREATE TABLE IF NOT EXISTS lifecycle (singleton INTEGER PRIMARY KEY CHECK(singleton=1), running INTEGER NOT NULL)");
        database.exec("CREATE TABLE IF NOT EXISTS tunnel_snapshot (tunnel_id TEXT PRIMARY KEY, payload TEXT NOT NULL)");
    });
}

std::optional<Incident> IntrusionStore::read() {
    const auto rows = database_->with([](db::Database& database) { return database.all("SELECT payload FROM incident WHERE singleton=1"); });
    if (rows.empty()) return std::nullopt;
    return Incident::from_json(lapilli::json::parse(db::as_text(rows.front().at(0)).value_or("")));
}

void IntrusionStore::save(const Incident& incident) {
    database_->with([&incident](db::Database& database) {
        database.run("INSERT INTO incident(singleton,payload) VALUES(1,?1) ON CONFLICT(singleton) DO UPDATE SET payload=excluded.payload",
                     {lapilli::json::stringify(incident.to_json())});
    });
}

bool IntrusionStore::was_running() {
    const auto rows = database_->with([](db::Database& database) { return database.all("SELECT running FROM lifecycle WHERE singleton=1"); });
    return !rows.empty() && db::as_integer(rows.front().at(0)) == 1;
}

void IntrusionStore::mark_running(bool running) {
    database_->with([running](db::Database& database) {
        database.run("INSERT INTO lifecycle(singleton,running) VALUES(1,?1) ON CONFLICT(singleton) DO UPDATE SET running=excluded.running",
                     {std::int64_t{running ? 1 : 0}});
    });
}

void IntrusionStore::save_tunnel(const std::string& id, const Json& config) {
    database_->with([&](db::Database& database) {
        database.run("INSERT OR IGNORE INTO tunnel_snapshot(tunnel_id,payload) VALUES(?1,?2)", {id, lapilli::json::stringify(config)});
    });
}

} // namespace excubitor::intrusion
