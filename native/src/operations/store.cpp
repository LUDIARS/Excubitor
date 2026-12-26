// Domain: federation
#include "operations/store.hpp"

#include "common/json_fields.hpp"

namespace excubitor::operations {
namespace {

constexpr const char* kColumns =
    "SELECT id, requested_by, requester_peer_id, target_kind, target_code, action, source, status, steps, error, meta, created_at, started_at, "
    "finished_at FROM federation_operations ";

/** A row someone broke by hand still shows, with nothing in it. */
Json parsed(const db::Value& value, Json fallback) {
    const auto text = db::as_text(value);
    auto json = text && !text->empty() ? lapilli::json::try_parse(*text) : std::nullopt;
    return json && json->type() == fallback.type() ? std::move(*json) : std::move(fallback);
}

Record record_of(const db::Row& row) {
    enum Column { kId, kBy, kPeer, kKind, kCode, kAction, kSource, kStatus, kSteps, kError, kMeta, kCreated, kStarted, kFinished };
    Record record;
    record.id = db::as_text(row[kId]).value_or("");
    record.requested_by = db::as_text(row[kBy]).value_or("");
    record.requester_peer_id = db::as_text(row[kPeer]);
    record.target.self = db::as_text(row[kKind]) == "excubitor";
    if (!record.target.self) record.target.code = db::as_text(row[kCode]).value_or("");
    record.action = db::as_text(row[kAction]).value_or("");
    record.source = db::as_text(row[kSource]).value_or("");
    record.status = db::as_text(row[kStatus]).value_or("");
    record.steps = parsed(row[kSteps], Json::array());
    record.error = db::as_text(row[kError]);
    record.meta = parsed(row[kMeta], Json::object());
    record.created_at = db::as_integer(row[kCreated]).value_or(0);
    record.started_at = db::as_integer(row[kStarted]);
    record.finished_at = db::as_integer(row[kFinished]);
    return record;
}

std::vector<Record> records_of(const std::vector<db::Row>& rows) {
    std::vector<Record> out;
    out.reserve(rows.size());
    for (const auto& row : rows) out.push_back(record_of(row));
    return out;
}

} // namespace

Json Record::summary() const {
    Json out = Json::object();
    out["id"] = id;
    out["requested_by"] = requested_by;
    out["target"] = target.json();
    out["action"] = action;
    out["status"] = status;
    out["source"] = source;
    out["error"] = fields::or_null(error);
    out["last_step"] = steps.empty() ? Json(nullptr) : fields::or_null(fields::text(steps.back(), "step"));
    out["created_at"] = created_at;
    out["started_at"] = fields::or_null(started_at);
    out["finished_at"] = fields::or_null(finished_at);
    return out;
}

Json Record::detail() const {
    Json out = summary();
    out["steps"] = steps;
    return out;
}

Record OperationStore::create(const NewOperation& given) {
    const db::Value code = given.target.self ? db::Value{} : db::Value{given.target.code};
    const db::Value peer = given.requester_peer_id ? db::Value{*given.requester_peer_id} : db::Value{};
    return database_.with([&](db::Database& db) {
        db.run("INSERT INTO federation_operations (id, requested_by, requester_peer_id, target_kind, target_code, action, source, status, steps, "
               "created_at, meta) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, 'queued', '[]', ?8, ?9)",
               {given.id, given.requested_by, peer, std::string(given.target.self ? "excubitor" : "service"), code, given.action, given.source,
                std::int64_t{given.now_ms}, lapilli::json::stringify(given.meta)});
        return record_of(db.all(std::string(kColumns) + "WHERE id = ?1", {given.id}).at(0));
    });
}

std::optional<Record> OperationStore::get(const std::string& id) {
    const auto rows = database_.with([&](db::Database& db) { return db.all(std::string(kColumns) + "WHERE id = ?1", {id}); });
    return rows.empty() ? std::nullopt : std::optional(record_of(rows.front()));
}

std::vector<Record> OperationStore::recent(int limit) {
    return records_of(database_.with([&](db::Database& db) {
        return db.all(std::string(kColumns) + "ORDER BY created_at DESC, rowid DESC LIMIT ?1", {std::int64_t{limit}});
    }));
}

std::vector<Record> OperationStore::with_status(const std::string& status) {
    return records_of(database_.with([&](db::Database& db) {
        return db.all(std::string(kColumns) + "WHERE status = ?1 ORDER BY created_at ASC, rowid ASC", {status});
    }));
}

void OperationStore::mark_running(const std::string& id, long long now_ms) {
    database_.with([&](db::Database& db) {
        return db.run("UPDATE federation_operations SET status = 'running', started_at = ?1 WHERE id = ?2", {std::int64_t{now_ms}, id});
    });
}

void OperationStore::append_step(const std::string& id, const StepResult& step) {
    database_.with([&](db::Database& db) {
        const auto rows = db.all("SELECT steps FROM federation_operations WHERE id = ?1", {id});
        if (rows.empty()) return 0;
        Json steps = parsed(rows.front()[0], Json::array());
        steps.push_back(step.to_json());
        return db.run("UPDATE federation_operations SET steps = ?1 WHERE id = ?2", {lapilli::json::stringify(steps), id});
    });
}

void OperationStore::set_meta(const std::string& id, const Json& meta) {
    database_.with([&](db::Database& db) {
        return db.run("UPDATE federation_operations SET meta = ?1 WHERE id = ?2", {lapilli::json::stringify(meta), id});
    });
}

void OperationStore::mark_restarting(const std::string& id, const Json& meta) {
    database_.with([&](db::Database& db) {
        return db.run("UPDATE federation_operations SET status = 'restarting', meta = ?1 WHERE id = ?2", {lapilli::json::stringify(meta), id});
    });
}

void OperationStore::finish(const std::string& id, const std::optional<std::string>& error, long long now_ms) {
    database_.with([&](db::Database& db) {
        return db.run("UPDATE federation_operations SET status = ?1, error = ?2, finished_at = ?3 WHERE id = ?4",
                      {std::string(error ? "failed" : "succeeded"), error ? db::Value{*error} : db::Value{}, std::int64_t{now_ms}, id});
    });
}

} // namespace excubitor::operations
