// Domain: compute
#include "aws_compute/job_journal.hpp"

#include "common/json_fields.hpp"
#include "log/log_query.hpp"
#include "mcp/arguments.hpp"
#include "process/process_log.hpp"

#include <lapilli/crypto.hpp>

#include <algorithm>
#include <cmath>
#include <regex>
#include <stdexcept>

namespace excubitor::aws_compute {
namespace {

constexpr long long kMaxTargets = 24;
constexpr const char* kColumns =
    "SELECT id, job_id, target, runner, launch_token, inputs, submission, release, resource_id, observation, issue, created_at, deadline, "
    "submitted_at, observed_at, stop_requested_at, released_at, fingerprint FROM aws_compute_jobs ";

ComputeJob job_of(const db::Row& row) {
    const auto text = [&row](std::size_t i) { return db::as_text(row[i]).value_or(""); };
    const auto json = [&row](std::size_t i) {
        const auto stored = db::as_text(row[i]);
        return stored && !stored->empty() ? lapilli::json::parse(*stored) : Json(nullptr);
    };
    const auto time = [&row](std::size_t i) -> std::optional<long long> {
        const auto stored = db::as_integer(row[i]);
        return stored ? std::optional<long long>(*stored) : std::nullopt;
    };
    ComputeJob job;
    job.id = text(0);
    job.job_id = text(1);
    job.target = json(2);
    job.runner = text(3);
    job.launch_token = text(4);
    job.inputs = json(5);
    job.submission = text(6);
    job.release = text(7);
    job.resource_id = db::as_text(row[8]);
    job.observation = json(9);
    job.issue = db::as_text(row[10]);
    job.created_at = time(11).value_or(0);
    job.deadline = time(12).value_or(0);
    job.submitted_at = time(13);
    job.observed_at = time(14);
    job.stop_requested_at = time(15);
    job.released_at = time(16);
    return job;
}

std::optional<ComputeJob> job_in(db::Database& db, const std::string& where, const std::vector<db::Value>& values) {
    const auto rows = db.all(kColumns + where, values);
    return rows.empty() ? std::nullopt : std::optional<ComputeJob>(job_of(rows[0]));
}

Json target_of(const db::Row& row) {
    auto target = parse_target(lapilli::json::parse(db::as_text(row[0]).value_or("")));
    if (!target) throw std::runtime_error("the stored AWS target is not valid");
    return std::move(*target);
}

std::optional<Json> target_in(db::Database& db, const std::string& id) {
    const auto rows = db.all("SELECT config FROM aws_compute_targets WHERE id = ?1", {id});
    return rows.empty() ? std::nullopt : std::optional<Json>(target_of(rows[0]));
}

bool busy(db::Database& db, const std::string& target) {
    return !db.all("SELECT 1 FROM aws_compute_jobs WHERE target_id = ?1 AND release IN ('pending', 'requested')", {target}).empty();
}

/** String#localeCompare for the names inputs may have (A-Z, 0-9, _): "_" before digits before letters. */
bool locale_less(const std::string& a, const std::string& b) {
    const auto rank = [](char c) { return c == '_' ? 0 : c; };
    return std::lexicographical_compare(a.begin(), a.end(), b.begin(), b.end(), [&](char left, char right) { return rank(left) < rank(right); });
}

std::vector<std::pair<std::string, Json>> sorted_inputs(const Json& inputs) {
    std::vector<std::pair<std::string, Json>> pairs;
    for (const auto& [name, value] : inputs.items()) pairs.emplace_back(name, value);
    std::sort(pairs.begin(), pairs.end(), [](const auto& a, const auto& b) { return locale_less(a.first, b.first); });
    return pairs;
}

Json iso(const std::optional<long long>& time) { return time ? Json(process::iso_time(*time)) : Json(nullptr); }

Json member_or_null(const Json& value, const char* key) {
    const Json* found = fields::member(value, key);
    return found ? *found : Json(nullptr);
}

Json iso_member(const Json& value, const char* key) {
    const Json* found = fields::member(value, key);
    return found && found->is_number() ? Json(process::iso_time(static_cast<long long>(found->get<double>()))) : Json(nullptr);
}

} // namespace

Json job_receipt(const ComputeJob& job) {
    Json receipt = Json::object();
    receipt["operation_id"] = job.id;
    receipt["job_id"] = job.job_id;
    receipt["target_id"] = fields::text_or_empty(job.target, "id");
    receipt["runner"] = job.runner;
    receipt["kind"] = fields::text_or_empty(job.target, "kind");
    receipt["submission"] = job.submission;
    receipt["release"] = job.release;
    receipt["resource_id"] = fields::or_null(job.resource_id);
    receipt["provider_state"] = member_or_null(job.observation, "state");
    receipt["containers"] = fields::list(job.observation, "containers");
    receipt["created_at"] = iso(job.created_at);
    receipt["deadline"] = iso(job.deadline);
    receipt["submitted_at"] = iso(job.submitted_at);
    receipt["observed_at"] = iso(job.observed_at);
    receipt["provider_created_at"] = iso_member(job.observation, "createdAt");
    receipt["started_at"] = iso_member(job.observation, "startedAt");
    receipt["stopped_at"] = iso_member(job.observation, "stoppedAt");
    receipt["stop_requested_at"] = iso(job.stop_requested_at);
    receipt["released_at"] = iso(job.released_at);
    receipt["issue"] = fields::or_null(job.issue);
    return receipt;
}

Json job_tags(const ComputeJob& job, const std::string& owner) {
    Json tags = Json::object();
    tags[kOwnerTag] = owner;
    tags[kTargetTag] = fields::text_or_empty(job.target, "id");
    tags[kOperationTag] = job.id;
    tags[kJobTag] = job.job_id;
    tags[kExpiryTag] = process::iso_time(job.deadline);
    return tags;
}

bool matches_job_tags(const Json& tags, const ComputeJob& job, const std::string& owner) {
    const Json wanted = job_tags(job, owner);
    for (const auto& [key, value] : wanted.items()) {
        if (fields::text(tags, key.c_str()) != value.get<std::string>()) return false;
    }
    return true;
}

bool is_expired_owned_resource(const Json& tags, const std::string& owner, long long now) {
    static const std::regex kOperation("[0-9a-f]{8}(?:-[0-9a-f]{4}){3}-[0-9a-f]{12}");
    const std::string expiry = fields::text_or_empty(tags, kExpiryTag);
    const auto expires = log::parse_timestamp(expiry);
    if (!expires || !std::isfinite(*expires) || *expires > static_cast<double>(now)) return false;
    return fields::text(tags, kOwnerTag) == owner && std::regex_match(fields::text_or_empty(tags, kOperationTag), kOperation) &&
           is_compute_id(fields::text_or_empty(tags, kTargetTag)) && is_job_id(fields::text_or_empty(tags, kJobTag)) &&
           process::iso_time(static_cast<long long>(*expires)) == expiry;
}

std::string ComputeRegistry::owner() {
    return database_.with([this](db::Database& db) {
        const auto read = [&db] {
            const auto rows = db.all("SELECT owner FROM aws_compute_identity WHERE id = 1");
            return rows.empty() ? std::nullopt : db::as_text(rows[0][0]);
        };
        if (const auto existing = read()) return *existing;
        db.run("INSERT OR IGNORE INTO aws_compute_identity(id, owner) VALUES (1, ?1)", {"excubitor-" + new_id_()});
        return read().value();
    });
}

std::vector<Json> ComputeRegistry::list() {
    const auto rows = database_.with([](db::Database& db) { return db.all("SELECT config FROM aws_compute_targets ORDER BY id"); });
    std::vector<Json> targets;
    for (const auto& row : rows) targets.push_back(target_of(row));
    return targets;
}

std::optional<Json> ComputeRegistry::get(const std::string& id) {
    return database_.with([&id](db::Database& db) { return target_in(db, id); });
}

std::string ComputeRegistry::put(const Json& target) {
    const std::string id = fields::text_or_empty(target, "id");
    std::string outcome = "saved";
    database_.transaction([&](db::Database& db) {
        if (busy(db, id)) {
            outcome = "target_busy";
            return;
        }
        if (!target_in(db, id) && db::as_integer(db.all("SELECT count(*) FROM aws_compute_targets")[0][0]).value_or(0) >= kMaxTargets) {
            outcome = "target_limit";
            return;
        }
        db.run("INSERT INTO aws_compute_targets(id, config) VALUES (?1, ?2) ON CONFLICT(id) DO UPDATE SET config = excluded.config", {id, lapilli::json::stringify(target)});
    });
    return outcome;
}

std::string ComputeRegistry::remove(const std::string& id) {
    std::string outcome;
    database_.transaction([&](db::Database& db) {
        if (busy(db, id)) outcome = "target_busy";
        else outcome = db.run("DELETE FROM aws_compute_targets WHERE id = ?1", {id}) > 0 ? "deleted" : "target_not_found";
    });
    return outcome;
}

JobJournal::Reservation JobJournal::reserve(const SubmitJob& input, long long now, bool configured) {
    const auto inputs = sorted_inputs(input.inputs);
    Json listed = Json::array();
    Json kept = Json::object();
    for (const auto& [name, value] : inputs) {
        listed.push_back(Json::array({name, value}));
        kept[name] = value;
    }
    const std::string fingerprint = lapilli::crypto::sha256_hex(lapilli::json::stringify(Json::array({input.target_id, input.runner, listed, input.deadline})));
    Reservation result;
    database_.transaction([&](db::Database& db) {
        const auto rows = db.all(std::string(kColumns) + "WHERE job_id = ?1", {input.job_id});
        if (!rows.empty()) {
            if (db::as_text(rows[0][17]) == fingerprint) result.job = job_of(rows[0]);
            else result.error = "job_conflict";
            return;
        }
        const auto target = target_in(db, input.target_id);
        const Json* runner = target ? find_runner(*target, input.runner) : nullptr;
        if (!target) result.error = "target_not_found";
        else if (!configured) result.error = "credentials_unavailable";
        else if (runner == nullptr) result.error = "runner_not_found";
        if (!result.error.empty()) return;
        const Json& allowed = fields::list(*runner, "inputKeys");
        for (const auto& [name, unused] : inputs) {
            (void)unused;
            if (std::find(allowed.begin(), allowed.end(), Json(name)) == allowed.end()) result.error = "invalid_inputs";
        }
        if (!result.error.empty()) return;
        if (input.deadline <= now) {
            result.error = "deadline_elapsed";
            return;
        }
        if (busy(db, input.target_id)) {
            result.error = "target_busy";
            return;
        }
        const long long deadline = std::min(input.deadline, now + static_cast<long long>(fields::number(*target, "maxRuntimeSeconds").value_or(0)) * 1000);
        const std::string id = new_id_();
        const std::string launch_token = new_id_();
        db.run("INSERT INTO aws_compute_jobs (id, job_id, target_id, target, runner, launch_token, fingerprint, inputs, submission, release, created_at, deadline, next_check_at) "
               "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, 'queued', 'pending', ?9, ?10, ?9)",
               {id, input.job_id, input.target_id, lapilli::json::stringify(*target), input.runner, launch_token, fingerprint, lapilli::json::stringify(kept),
                static_cast<std::int64_t>(now), static_cast<std::int64_t>(deadline)});
        result.job = job_in(db, "WHERE id = ?1", {id});
        result.created = true;
    });
    return result;
}

std::optional<ComputeJob> JobJournal::get(const std::string& id) {
    return database_.with([&id](db::Database& db) { return job_in(db, "WHERE id = ?1", {id}); });
}

std::optional<ComputeJob> JobJournal::named(const std::string& job_id) {
    return database_.with([&job_id](db::Database& db) { return job_in(db, "WHERE job_id = ?1", {job_id}); });
}

std::vector<ComputeJob> JobJournal::list(bool active, long long limit, long long offset) {
    const auto rows = database_.with([&](db::Database& db) {
        return db.all(std::string(kColumns) + (active ? "WHERE release IN ('pending', 'requested') " : "") + "ORDER BY created_at DESC, id DESC LIMIT ?1 OFFSET ?2",
                      {static_cast<std::int64_t>(limit), static_cast<std::int64_t>(offset)});
    });
    std::vector<ComputeJob> jobs;
    for (const auto& row : rows) jobs.push_back(job_of(row));
    return jobs;
}

std::optional<ComputeJob> JobJournal::take_due(long long now, long long retry_at, bool allow_launch) {
    std::optional<ComputeJob> job;
    database_.transaction([&](db::Database& db) {
        job = job_in(db,
                     "WHERE release IN ('pending', 'requested') AND (next_check_at <= ?1 OR (release = 'pending' AND deadline <= ?1)) "
                     "AND (?2 OR submission <> 'queued' OR release = 'requested' OR deadline <= ?1) "
                     "ORDER BY CASE WHEN release = 'requested' OR deadline <= ?1 THEN 0 WHEN submission = 'queued' THEN 2 ELSE 1 END, next_check_at, created_at LIMIT 1",
                     {static_cast<std::int64_t>(now), static_cast<std::int64_t>(allow_launch ? 1 : 0)});
        if (job) db.run("UPDATE aws_compute_jobs SET next_check_at = ?1 WHERE id = ?2", {static_cast<std::int64_t>(retry_at), job->id});
    });
    return job;
}

int JobJournal::run(const std::string& sql, const std::vector<db::Value>& values) {
    return database_.with([&](db::Database& db) { return db.run(sql, values); });
}

bool JobJournal::claim_launch(const std::string& id, long long now) {
    return run("UPDATE aws_compute_jobs SET submission = 'submitting', submitted_at = ?1, inputs = NULL "
               "WHERE id = ?2 AND submission = 'queued' AND stop_requested_at IS NULL AND deadline > ?1",
               {static_cast<std::int64_t>(now), id}) == 1;
}

void JobJournal::finish_without_resource(const std::string& id, const std::string& submission, const std::string& issue, long long now) {
    run("UPDATE aws_compute_jobs SET submission = ?1, release = 'not_allocated', inputs = NULL, issue = ?2, released_at = ?3 "
        "WHERE id = ?4 AND resource_id IS NULL AND submission IN ('queued', 'submitting')",
        {submission, issue, static_cast<std::int64_t>(now), id});
}

void JobJournal::launch_unconfirmed(const std::string& id) {
    run("UPDATE aws_compute_jobs SET submission = 'unknown', issue = 'launch_unconfirmed' WHERE id = ?1 AND submission = 'submitting' AND resource_id IS NULL", {id});
}

void JobJournal::launched(const std::string& id, const std::string& resource_id, long long now) {
    run("UPDATE aws_compute_jobs SET submission = 'accepted', resource_id = ?1, issue = NULL, next_check_at = ?2 "
        "WHERE id = ?3 AND submission IN ('submitting', 'unknown') AND resource_id IS NULL",
        {resource_id, static_cast<std::int64_t>(now), id});
}

std::optional<ComputeJob> JobJournal::request_stop(const std::string& id, long long now) {
    run("UPDATE aws_compute_jobs SET release = 'requested', stop_requested_at = ?1, next_check_at = ?1 WHERE id = ?2 AND release = 'pending'", {static_cast<std::int64_t>(now), id});
    return get(id);
}

void JobJournal::observed(const std::string& id, const Json& observation, long long now) {
    run("UPDATE aws_compute_jobs SET submission = 'accepted', resource_id = ?1, observation = ?2, observed_at = ?3, issue = NULL, "
        "release = CASE WHEN ?4 THEN 'confirmed' ELSE release END, released_at = CASE WHEN ?4 THEN ?3 ELSE released_at END "
        "WHERE id = ?5 AND release IN ('pending', 'requested') AND submission IN ('submitting', 'unknown', 'accepted') AND (resource_id IS NULL OR resource_id = ?1)",
        {fields::text_or_empty(observation, "id"), lapilli::json::stringify(observation), static_cast<std::int64_t>(now),
         static_cast<std::int64_t>(fields::is_true(observation, "terminal") ? 1 : 0), id});
}

void JobJournal::set_issue(const std::string& id, const std::string& issue) {
    run("UPDATE aws_compute_jobs SET issue = ?1 WHERE id = ?2 AND release IN ('pending', 'requested')", {issue, id});
}

} // namespace excubitor::aws_compute
