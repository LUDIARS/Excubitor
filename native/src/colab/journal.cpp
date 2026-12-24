// Domain: compute
// @spec 実行と解放
#include "colab/journal.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"

#include <lapilli/crypto.hpp>

#include <stdexcept>

namespace excubitor::colab {
namespace {

std::optional<Job> job_in(db::Database& db, const std::string& where, const std::string& value) {
    const auto rows = db.all("SELECT state FROM colab_site_jobs WHERE " + where, {value});
    return rows.empty() ? std::nullopt : std::optional<Job>(Job{lapilli::json::parse(db::as_text(rows[0][0]).value_or(""))});
}

} // namespace

std::string Job::text(const char* key) const { return fields::text_or_empty(state, key); }

std::string Job::folder() const { return node_path::join(fields::text_or_empty(state["cli"], "jobRoot"), id()); }

Json Job::receipt() const {
    Json receipt = Json::object();
    receipt["id"] = state["id"];
    for (const char* key : {"programId", "sourceRevision", "gpu"}) receipt[key] = state["request"][key];
    for (const char* key : {"phase", "outcome", "stopReason", "createdAt", "deadlineAt", "files", "events"}) receipt[key] = state[key];
    return receipt;
}

std::string fingerprint(const Json& request) {
    Json parts = Json::array();
    for (const char* key : {"ownerId", "ownerStart", "programId", "sourceRevision", "programSha256", "gpu", "deadlineAt", "code", "data"}) parts.push_back(request[key]);
    return lapilli::crypto::sha256_hex(lapilli::json::stringify(parts));
}

std::optional<Job> Journal::read(const char* where, const std::string& value) {
    return database_.with([&](db::Database& db) { return job_in(db, where, value); });
}

Journal::Reservation Journal::reserve(const Json& request, const Json& cli, const Json& program, long long now, long long deadline) {
    Reservation result;
    const std::string print = fingerprint(request);
    const std::string key = fields::text_or_empty(request, "idempotencyKey");
    database_.transaction([&](db::Database& db) {
        if (auto existing = job_in(db, "idempotency_key = ?1", key)) {
            result.conflict = existing->text("fingerprint") != print;
            if (!result.conflict) result.job = std::move(existing);
            return;
        }
        if (job_in(db, "active = 1 AND ?1 = ''", "")) return;
        Json accepted = Json::object();
        accepted["at"] = now;
        accepted["phase"] = "accepted";
        Json state = Json::object();
        state["id"] = new_id_();
        state["fingerprint"] = print;
        state["request"] = request;
        state["cli"] = cli;
        state["program"] = program;
        state["phase"] = "accepted";
        state["createdAt"] = now;
        state["deadlineAt"] = deadline;
        state["endpoint"] = nullptr;
        state["allocationAttempted"] = false;
        state["stopReason"] = nullptr;
        state["outcome"] = nullptr;
        state["files"] = Json::array();
        state["events"] = Json::array({std::move(accepted)});
        result.job = Job{std::move(state)};
        result.created = true;
        db.run("INSERT INTO colab_site_jobs (id, idempotency_key, active, state) VALUES (?1, ?2, 1, ?3)", {result.job->id(), key, lapilli::json::stringify(result.job->state)});
    });
    return result;
}

Job Journal::update(const std::string& id, const Json& changes, long long now) {
    Job result;
    database_.transaction([&](db::Database& db) {
        auto job = job_in(db, "id = ?1", id);
        if (!job) throw std::runtime_error("colab_job_missing");
        result = std::move(*job);
        const std::string before = result.phase();
        const std::string after = fields::text(changes, "phase").value_or(before);
        // Trying again to release keeps saying "unknown" until Google confirms that it is gone.
        if (before == "released" || (before == "release_unknown" && after == "releasing")) return;
        if (after != before) {
            Json event = Json::object();
            event["at"] = now;
            event["phase"] = after;
            result.state["events"].push_back(std::move(event));
        }
        for (const auto& [key, value] : changes.items()) result.state[key] = value;
        db.run("UPDATE colab_site_jobs SET active = ?1, state = ?2 WHERE id = ?3",
               {static_cast<std::int64_t>(after == "released" ? 0 : 1), lapilli::json::stringify(result.state), id});
    });
    return result;
}

} // namespace excubitor::colab
