// Domain: compute
#include "aws_compute/worker.hpp"

#include "common/json_fields.hpp"
#include "process/process_log.hpp"

#include <algorithm>
#include <stdexcept>

namespace excubitor::aws_compute {
namespace {

constexpr long long kLookEveryMs = 15'000;
constexpr long long kSweepEveryMs = 5 * 60'000;
constexpr int kMaxPages = 100;
constexpr std::size_t kMaxReported = 100;

const Json& tags_of(const Json& resource) {
    static const Json kNone = Json::object();
    const Json* tags = fields::member(resource, "tags");
    return tags ? *tags : kNone;
}

bool may_end(const std::optional<Json>& target, const std::string& scope) {
    return target && fields::text_or_empty(*target, "orphanPolicy") == "terminate" && inventory_scope(*target) == scope;
}

} // namespace

void ComputeWorker::step(const std::function<bool()>& allow_launch) {
    const long long now = now_ms_();
    const auto job = journal_.take_due(now, now + kLookEveryMs, allow_launch());
    if (!job || !job->active()) return;
    const bool queued = job->submission == "queued";
    if (queued && (job->stop_requested_at || job->deadline <= now)) {
        journal_.finish_without_resource(job->id, "discarded", job->stop_requested_at ? "cancelled_before_submit" : "deadline_elapsed", now_ms_());
        return;
    }
    if (job->deadline <= now && job->release == "pending") (void)journal_.request_stop(job->id, now);

    std::unique_ptr<ComputeProvider> provider;
    try {
        provider = provider_(job->target);
    } catch (const std::exception&) {
        // Nothing can have been started in this step.
        if (queued) journal_.finish_without_resource(job->id, "rejected", "credentials_unavailable", now_ms_());
        else journal_.set_issue(job->id, "credentials_unavailable");
        return;
    }
    if (queued) launch(*job, *provider, allow_launch);
    else inspect(*job, *provider);
}

void ComputeWorker::launch(const ComputeJob& job, ComputeProvider& provider, const std::function<bool()>& allow_launch) {
    std::function<std::string()> start;
    try {
        if (!job.inputs.is_object()) throw std::runtime_error("queued_inputs_missing");
        start = provider.prepare({job.launch_token, job.runner, job.inputs, job.deadline, job_tags(job, registry_.owner())});
    } catch (const std::exception&) {
        journal_.finish_without_resource(job.id, "rejected", "invalid_runner_configuration", now_ms_());
        return;
    }
    if (!allow_launch() || !journal_.claim_launch(job.id, now_ms_())) return;
    std::string resource;
    try {
        resource = start();
    } catch (const std::exception& error) {
        if (is_definite_launch_rejection(error)) journal_.finish_without_resource(job.id, "rejected", "launch_rejected", now_ms_());
        else journal_.launch_unconfirmed(job.id);
        return;
    }
    journal_.launched(job.id, resource, now_ms_());
}

void ComputeWorker::inspect(const ComputeJob& job, ComputeProvider& provider) {
    // A process that ended in the middle leaves "submitting"; whatever comes of it, it is never started again.
    journal_.launch_unconfirmed(job.id);
    const std::string owner = registry_.owner();
    std::optional<Json> resource;
    try {
        resource = job.resource_id ? provider.describe(*job.resource_id) : provider.reconcile(job.launch_token, job_tags(job, owner));
    } catch (const std::exception&) {
        journal_.set_issue(job.id, "observation_failed");
        return;
    }
    if (!resource) {
        journal_.set_issue(job.id, "resource_not_visible");
        return;
    }
    const std::string id = fields::text_or_empty(*resource, "id");
    if ((job.resource_id && *job.resource_id != id) || !matches_job_tags(tags_of(*resource), job, owner)) {
        journal_.set_issue(job.id, "resource_mismatch");
        return;
    }
    const long long now = now_ms_();
    journal_.observed(job.id, *resource, now);
    if (fields::is_true(*resource, "terminal") || fields::is_true(*resource, "stopping")) return;
    const auto current = journal_.get(job.id);
    if (!current || current->resource_id != id || current->release == "confirmed") return;
    const std::string state = fields::text_or_empty(*resource, "state");
    const bool halted = fields::text_or_empty(job.target, "kind") == "ec2" && (state == "stopping" || state == "stopped");
    if (current->release != "requested" && current->deadline > now && !halted) return;
    (void)journal_.request_stop(job.id, now);
    try {
        provider.stop(id);
    } catch (const std::exception&) {
        journal_.set_issue(job.id, "release_failed");
    }
    // Only the next look at it says that it is gone, never the answer to the stop.
}

Json OrphanSweep::report() const {
    std::lock_guard lock(mutex_);
    return last_;
}

void OrphanSweep::step() {
    if (!round_) {
        if (now_ms_() < next_round_) return;
        begin();
    }
    if (round_ && advance(*round_)) return;
    if (round_) {
        Json done = Json::object();
        done["completed_at"] = process::iso_time(now_ms_());
        done["errors"] = round_->errors;
        done["expired"] = round_->expired;
        done["resources"] = std::move(round_->resources);
        std::lock_guard lock(mutex_);
        last_ = std::move(done);
    }
    round_.reset();
    next_round_ = now_ms_() + kSweepEveryMs;
}

void OrphanSweep::begin() {
    const auto targets = registry_.list();
    if (targets.empty()) {
        std::lock_guard lock(mutex_);
        last_ = nullptr;
        return;
    }
    // Not emplace(): clang does not see that a nested class with default member values can be made from nothing.
    Round& round = round_.emplace(Round{});
    round.owner = registry_.owner();
    for (const Json& target : targets) {
        round.targets[fields::text_or_empty(target, "id")] = target;
        const std::string name = inventory_scope(target);
        const auto same = std::find_if(round.scopes.begin(), round.scopes.end(), [&name](const Scope& scope) { return scope.name == name; });
        if (same == round.scopes.end()) round.scopes.push_back({name, target});
        else same->target = target;
    }
}

void OrphanSweep::next_scope(Round& round) const {
    ++round.scope;
    round.pages = 0;
    round.cursor.clear();
    round.page.reset();
    round.next = 0;
}

bool OrphanSweep::advance(Round& round) {
    while (round.scope < round.scopes.size()) {
        const Scope& scope = round.scopes[round.scope];
        try {
            if (!round.page) {
                round.client = provider_(scope.target);
                auto page = round.client->inventory(round.owner, round.cursor);
                round.cursor = std::move(page.cursor);
                round.page = std::move(page.resources);
                round.next = 0;
                ++round.pages;
                return true;
            }
            while (round.next < round.page->size()) {
                const Json resource = (*round.page)[round.next++];
                if (look_at(round, resource, scope.name)) return true;
            }
        } catch (const std::exception&) {
            // One region or cluster that cannot be read does not keep the others from being swept.
            ++round.errors;
            next_scope(round);
            return true;
        }
        round.page.reset();
        if (!round.cursor.empty() && round.pages < kMaxPages) continue;
        if (!round.cursor.empty()) ++round.errors;
        next_scope(round);
    }
    return false;
}

bool OrphanSweep::look_at(Round& round, const Json& resource, const std::string& scope) {
    if (!is_orphan(resource, round.owner, scope)) return false;
    ++round.expired;
    const std::string id = fields::text_or_empty(resource, "id");
    const std::string target = fields::text_or_empty(tags_of(resource), kTargetTag);
    const auto before = round.targets.find(target);
    std::string action = "reported";
    bool asked = false;
    if (!fields::is_true(resource, "stopping") && before != round.targets.end() && fields::text_or_empty(before->second, "orphanPolicy") == "terminate" &&
        may_end(registry_.get(target), scope)) {
        asked = true;
        try {
            const auto latest = round.client->describe(id);
            if (latest && fields::text(*latest, "id") == id && fields::text(tags_of(*latest), kTargetTag) == target && !fields::is_true(*latest, "stopping") &&
                may_end(registry_.get(target), scope) && is_orphan(*latest, round.owner, scope)) {
                round.client->stop(id);
                action = "stop_requested";
            }
        } catch (const std::exception&) {
            action = "stop_failed";
            ++round.errors;
        }
    }
    if (round.resources.size() < kMaxReported) {
        Json seen = Json::object();
        seen["resource_id"] = id;
        seen["target_id"] = target;
        seen["expires_at"] = fields::text_or_empty(tags_of(resource), kExpiryTag);
        seen["action"] = action;
        round.resources.push_back(std::move(seen));
    }
    return asked;
}

bool OrphanSweep::is_orphan(const Json& resource, const std::string& owner, const std::string& scope) {
    const Json& tags = tags_of(resource);
    if (fields::text(tags, kOwnerTag) != owner) return false;
    const bool terminal = fields::is_true(resource, "terminal");
    const auto job = journal_.get(fields::text_or_empty(tags, kOperationTag));
    if (job && job->active()) {
        // ECS does not list what a token started among what has stopped: a task that ended at once is recognized here, by its
        // token and its tags.
        const bool stopped_task = fields::text_or_empty(job->target, "kind") == "fargate" && terminal && fields::text(resource, "launchToken") == job->launch_token;
        const bool same = job->resource_id ? *job->resource_id == fields::text_or_empty(resource, "id") : stopped_task;
        if (inventory_scope(job->target) == scope && same && matches_job_tags(tags, *job, owner)) journal_.observed(job->id, resource, now_ms_());
        return false;
    }
    return !terminal && is_expired_owned_resource(tags, owner, now_ms_());
}

} // namespace excubitor::aws_compute
