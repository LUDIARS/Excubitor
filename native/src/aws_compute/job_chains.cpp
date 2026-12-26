// Domain: compute
#include "aws_compute/job_chains.hpp"

#include "chain/step_units.hpp"
#include "common/json_fields.hpp"

#include <algorithm>
#include <utility>

namespace excubitor::aws_compute {
namespace {

using chain::chain_value;
using chain::OwnError;
using portus::UnitEffect;

/** The number the ledger keeps. */
constexpr std::uint16_t kRecorded = 19;
constexpr std::int64_t kTimeoutMs = 60'000;

void refuse(const celeritas::Reply& reply, OwnError error, const std::string& message = {}) { (void)reply.refuse(chain::own_refusal(error, message)); }

} // namespace

portus::ChainOperation job_chain_declaration() {
    portus::ChainOperation out;
    out.operation = kRecorded;
    out.root_name = "aws-job-submit";
    out.timeout_ms = kTimeoutMs;
    out.durable = true;
    out.required_units = 3;
    out.required_depth = 2;
    return out;
}

std::vector<celeritas::Operation> JobChains::operations() {
    const auto short_one = [this](std::uint16_t number, void (JobChains::*answer)(const portus::Json&, const celeritas::Reply&) const) {
        return chain::own_operation(number, [this, answer](celeritas::Request&& request, const celeritas::Reply& reply) {
            if (!deps_.permitted(request.caller.service)) return refuse(reply, OwnError::forbidden);
            (this->*answer)(request.params, reply);
        });
    };
    return {chain::own_operation(chain::kAwsJobSubmit, [this](celeritas::Request&& request, const celeritas::Reply& reply) { submit(request, reply); }),
            short_one(chain::kAwsJobRead, &JobChains::read), short_one(chain::kAwsJobCancel, &JobChains::cancel), short_one(chain::kAwsTargetList, &JobChains::targets)};
}

void JobChains::submit(const celeritas::Request& request, const celeritas::Reply& reply) {
    const std::string& caller = request.caller.service;
    if (!chain::only(request.params, {"ctx", "job"}, reply)) return;
    const auto context = chain::context_of(request.params, reply);
    if (!context) return;
    const auto* wanted = request.params.find("job");
    const auto job = wanted != nullptr ? parse_submit(lapilli::json::parse(wanted->dump())) : std::nullopt;
    if (!job) return refuse(reply, OwnError::invalid_argument, "job is not what aws.job.submit takes");
    if (!deps_.permitted(caller)) return refuse(reply, OwnError::forbidden);
    // One that is there already is only read.
    if (!deps_.chains->known({caller, context->chain, context->call}) && !deps_.allow_launch()) return (void)reply.refuse(chain::own_refusal(OwnError::rejected, "launch_disabled", false));
    const auto until = (std::min<std::int64_t>)(context->deadline_ms.value_or(INT64_MAX), deps_.now_ms() + kTimeoutMs);
    chain::start_chain(*deps_.chains, *deps_.carriage, caller, reply,
                       {kRecorded, 1, *context, portus::chain_request_digest(kRecorded, 1, request.params, {}), [this, job = *job, until](const portus::ChainKey& key) {
                            work_.start([this, key, job, until](const std::atomic<bool>& stopping) { follow(key, job, until, stopping); });
                        }});
}

void JobChains::follow(const portus::ChainKey& key, const SubmitJob& job, std::int64_t until_ms, const std::atomic<bool>& stopping) const {
    chain::StepUnits units(*deps_.chains, key);
    const auto reserve = units.add("reserve");
    const auto launch = units.add("launch", {.after = reserve, .start = false});
    std::string unit = reserve;
    try {
        // The same job again is the one that is there: it is not started twice.
        const auto reserved = deps_.journal->reserve(job, deps_.now_ms(), deps_.configured());
        if (!reserved.job) {
            units.failed(reserve, {chain::kind_of(reserved.error, "", "not-reserved"), reserved.error == "target_busy", {}}, UnitEffect::none);
            return units.end(UnitEffect::none);
        }
        const std::string id = reserved.job->id;
        units.done(reserve, UnitEffect::committed, chain_value(Json{{"operationId", id}, {"deadline", job_receipt(*reserved.job)["deadline"]}}));
        units.start(launch);
        unit = launch;
        // When the time is over the chain says so itself; the job goes on.
        while (deps_.now_ms() < until_ms) {
            const auto now = deps_.journal->get(id);
            if (now && now->submission == "accepted") {
                units.done(launch, UnitEffect::committed, chain_value(Json{{"resourceId", now->resource_id.value_or("")}, {"kind", fields::text_or_empty(now->target, "kind")}}));
                return units.end(UnitEffect::none, chain_value(job_receipt(*now)));
            }
            if (now && (now->submission == "rejected" || now->submission == "discarded")) {
                units.failed(launch, {chain::kind_of(now->issue.value_or(""), "", "launch-rejected"), false, {}}, UnitEffect::none);
                return units.end(UnitEffect::none);
            }
            if (!chain::wait_for(stopping, deps_.look_every)) return;
        }
    } catch (const std::exception&) {
        // Why is left out: it may hold what the Vault said.
        deps_.log(50, "AWS job request failed", Json{{"job", job.job_id}});
        units.failed(unit, {"journal-unavailable", true, {}}, UnitEffect::unknown);
        units.end(UnitEffect::none);
    }
}

void JobChains::read(const portus::Json& params, const celeritas::Reply& reply) const {
    if (!chain::only(params, {"operationId", "jobId"}, reply)) return;
    const std::string id = chain::text_in(params, "operationId");
    const std::string name = chain::text_in(params, "jobId");
    if (id.empty() == name.empty()) return refuse(reply, OwnError::invalid_argument, "one of operationId and jobId is needed");
    const auto job = id.empty() ? deps_.journal->named(name) : deps_.journal->get(id);
    if (!job) return (void)reply.refuse(chain::own_refusal(OwnError::rejected, "job_not_found", false));
    chain::finish(reply, chain_value(Json{{"job", job_receipt(*job)}}));
}

void JobChains::cancel(const portus::Json& params, const celeritas::Reply& reply) const {
    if (!chain::only(params, {"operationId"}, reply)) return;
    const auto job = deps_.journal->request_stop(chain::text_in(params, "operationId"), deps_.now_ms());
    if (!job) return (void)reply.refuse(chain::own_refusal(OwnError::rejected, "job_not_found", false));
    chain::finish(reply, chain_value(Json{{"job", job_receipt(*job)}}));
}

void JobChains::targets(const portus::Json& params, const celeritas::Reply& reply) const {
    if (!chain::only(params, {}, reply)) return;
    chain::finish(reply, chain_value(Json{{"targets", deps_.registry->list()}, {"owner", deps_.registry->owner()}, {"credentials", Json{{"configured", deps_.configured()}}}}));
}

} // namespace excubitor::aws_compute
