// Domain: compute
// The targets, this site's name on AWS and the jobs in data/excubitor.sqlite (src/aws-compute/registry.ts, job-journal.ts,
// job-receipt.ts, resource-tags.ts). A job is written down before anything is asked of AWS, so a process that ends in between
// never starts the same job twice. The rows are the Node version's.
#pragma once

#include "aws_compute/target_schema.hpp"
#include "db/shared_database.hpp"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::aws_compute {

/** A job's row. */
struct ComputeJob {
    std::string id;
    std::string job_id;
    Json target;
    std::string runner;
    std::string launch_token;
    /** Null once it was handed to AWS. */
    Json inputs;
    /** queued, submitting, unknown, accepted, rejected, discarded */
    std::string submission;
    /** pending, requested, confirmed, not_allocated */
    std::string release;
    std::optional<std::string> resource_id;
    /** What AWS last said (aws_compute/provider.hpp). */
    Json observation;
    std::optional<std::string> issue;
    long long created_at = 0;
    long long deadline = 0;
    std::optional<long long> submitted_at;
    std::optional<long long> observed_at;
    std::optional<long long> stop_requested_at;
    std::optional<long long> released_at;
    [[nodiscard]] bool active() const { return release == "pending" || release == "requested"; }
};

/** toJobReceipt: what the API says of a job. No input, no launch token. */
Json job_receipt(const ComputeJob& job);

inline constexpr const char* kOwnerTag = "ludiars:owner";
inline constexpr const char* kTargetTag = "ludiars:target-id";
inline constexpr const char* kOperationTag = "ludiars:operation-id";
inline constexpr const char* kJobTag = "ludiars:job-id";
inline constexpr const char* kExpiryTag = "ludiars:expires-at";

/** The tags on what a job starts, in this order. */
Json job_tags(const ComputeJob& job, const std::string& owner);
bool matches_job_tags(const Json& tags, const ComputeJob& job, const std::string& owner);
/** isExpiredOwnedResource: this site started it, and its time is over. */
bool is_expired_owned_resource(const Json& tags, const std::string& owner, long long now);

class ComputeRegistry {
public:
    ComputeRegistry(db::SharedDatabase& database, std::function<std::string()> new_id) : database_(database), new_id_(std::move(new_id)) {}

    /** "excubitor-<uuid>", made the first time. */
    std::string owner();
    std::vector<Json> list();
    /** Null when there is none. Throws when the stored one is not valid. */
    std::optional<Json> get(const std::string& id);
    /** "saved", "target_busy" or "target_limit" */
    std::string put(const Json& target);
    /** "deleted", "target_busy" or "target_not_found" */
    std::string remove(const std::string& id);

private:
    db::SharedDatabase& database_;
    std::function<std::string()> new_id_;
};

class JobJournal {
public:
    JobJournal(db::SharedDatabase& database, std::function<std::string()> new_id) : database_(database), new_id_(std::move(new_id)) {}

    struct Reservation {
        std::optional<ComputeJob> job;
        bool created = false;
        std::string error;
    };
    Reservation reserve(const SubmitJob& input, long long now, bool configured);
    std::optional<ComputeJob> get(const std::string& id);
    /** By the name whoever asked for it gave it. */
    std::optional<ComputeJob> named(const std::string& job_id);
    std::vector<ComputeJob> list(bool active, long long limit, long long offset);
    /** The next job to look at; it comes again at `retry_at`. */
    std::optional<ComputeJob> take_due(long long now, long long retry_at, bool allow_launch);
    /** False: it was cancelled or its time is over meanwhile. */
    bool claim_launch(const std::string& id, long long now);
    void finish_without_resource(const std::string& id, const std::string& submission, const std::string& issue, long long now);
    void launch_unconfirmed(const std::string& id);
    void launched(const std::string& id, const std::string& resource_id, long long now);
    std::optional<ComputeJob> request_stop(const std::string& id, long long now);
    void observed(const std::string& id, const Json& observation, long long now);
    void set_issue(const std::string& id, const std::string& issue);

private:
    int run(const std::string& sql, const std::vector<db::Value>& values);
    db::SharedDatabase& database_;
    std::function<std::string()> new_id_;
};

} // namespace excubitor::aws_compute
