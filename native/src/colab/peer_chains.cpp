// Domain: compute
#include "colab/peer_chains.hpp"

#include "chain/step_units.hpp"
#include "common/json_fields.hpp"
#include "common/temp_folder.hpp"

#include <lapilli/fs.hpp>

#include <algorithm>
#include <array>
#include <optional>
#include <string_view>
#include <utility>

namespace excubitor::colab {
namespace {

using chain::chain_value;
using chain::OwnError;
using portus::UnitEffect;

/** The numbers the ledger keeps. */
constexpr std::uint16_t kSubmitRecorded = 20;
constexpr std::uint16_t kReadRecorded = 21;
constexpr std::uint16_t kCancelRecorded = 22;
/** Twelve hours of a program, the request and the release. */
constexpr std::int64_t kSubmitTimeoutMs = 43'290'000;
/** The site is asked for thirty seconds at most. */
constexpr std::int64_t kOnceTimeoutMs = 35'000;
constexpr const char* kPrefix = "colab_";

void refuse(const celeritas::Reply& reply, OwnError error, const std::string& message = {}) { (void)reply.refuse(chain::own_refusal(error, message)); }
void reject(const celeritas::Reply& reply, const char* reason) { (void)reply.refuse(chain::own_refusal(OwnError::rejected, reason, false)); }

bool unverified(const PeerAnswer& answer) { return answer.status == 502; }

std::string error_of(const PeerAnswer& answer) { return fields::text_or_empty(answer.value, "error"); }

portus::ChainOperation once_declaration(std::uint16_t number, const char* name, bool writes) {
    portus::ChainOperation out;
    out.operation = number;
    out.root_name = name;
    out.timeout_ms = kOnceTimeoutMs;
    out.durable = writes;
    out.read_only = !writes;
    out.required_units = 3;
    out.required_depth = 2;
    return out;
}

/** The units of one job, moved on by what the site says of it. */
class JobUnits {
public:
    JobUnits(chain::ServiceChains& chains, const portus::ChainKey& key) : units_(chains, key) {
        const auto check = units_.add("peer-check");
        units_.done(check, UnitEffect::none);
        site_ = units_.add("site-job", {.after = check});
        accept_ = units_.add("accept", {.under = site_});
    }

    /** The site took nothing, or nobody knows. */
    void refused(const portus::ChainProblem& problem, UnitEffect effect) {
        units_.failed(accept_, problem, effect);
        units_.done(site_, UnitEffect::none);
        units_.end(UnitEffect::none);
    }

    void accepted(const Json& receipt) {
        units_.done(accept_, UnitEffect::committed, chain_value(Json{{"id", receipt["id"]}, {"deadlineAt", receipt["deadlineAt"]}}));
        session_ = units_.add("session", {.under = site_, .after = accept_});
        steps_[0] = units_.add("allocate", {.under = session_});
        steps_[1] = units_.add("execute", {.under = session_, .after = steps_[0], .start = false});
        steps_[2] = units_.add("collect", {.under = session_, .after = steps_[1], .start = false});
    }

    /** `cancelled`: because this chain was. */
    void show(const Json& receipt, bool cancelled) {
        if (step_ == 0 && reached(receipt, "executing")) next();
        if (step_ == 1 && reached(receipt, "collecting")) next();
        const auto outcome = fields::text(receipt, "outcome");
        if (!outcome || step_ == steps_.size()) return;
        const auto& files = fields::list(receipt, "files");
        const auto stop = fields::text(receipt, "stopReason");
        const std::string& unit = steps_[step_];
        if (step_ == 2 && !stop && !files.empty()) {
            // A program that says it failed was run and looked at all the same.
            units_.done(unit, UnitEffect::none, chain_value(Json{{"files", files}}));
        } else if (cancelled && stop) {
            units_.cancelled(unit, used(receipt));
        } else {
            static constexpr std::array<const char*, 3> kWhy{"allocation-failed", "program-failed", "artifact-invalid"};
            const std::string why = !stop ? kWhy[step_] : *stop == "deadline" ? "deadline-elapsed" : *stop;
            units_.failed(unit, {why, false, {}}, used(receipt));
        }
        step_ = steps_.size();
    }

    /** The runtime is gone, or nobody could say so. */
    void ended(const Json& receipt, bool released, bool cancelled) {
        const auto effect = used(receipt);
        const auto data = chain_value(receipt);
        if (!released) units_.failed(session_, {"release-unknown", false, {}}, UnitEffect::unknown);
        else if (cancelled) units_.cancelled(session_, effect);
        else units_.done(session_, effect, chain_value(Json{{"outcome", receipt["outcome"]}, {"released", true}}));
        if (cancelled) {
            units_.cancelled(site_, UnitEffect::none);
            units_.end_cancelled(UnitEffect::none, data);
        } else {
            units_.done(site_, UnitEffect::none);
            units_.end(UnitEffect::none, data);
        }
    }

private:
    static bool reached(const Json& receipt, const char* phase) {
        return std::ranges::any_of(fields::list(receipt, "events"), [&](const Json& event) { return fields::text(event, "phase") == phase; });
    }
    /** What is left of it: the units of Google's that were used. */
    static UnitEffect used(const Json& receipt) { return reached(receipt, "allocating") ? UnitEffect::committed : UnitEffect::none; }
    void next() {
        units_.done(steps_[step_], step_ == 0 ? UnitEffect::committed : UnitEffect::none);
        units_.start(steps_[++step_]);
    }

    chain::StepUnits units_;
    std::string site_;
    std::string accept_;
    std::string session_;
    std::array<std::string, 3> steps_;
    /** The one under way. */
    std::size_t step_ = 0;
};

} // namespace

std::vector<portus::ChainOperation> peer_chain_declarations() {
    portus::ChainOperation submit;
    submit.operation = kSubmitRecorded;
    submit.root_name = "colab-peer-job";
    submit.timeout_ms = kSubmitTimeoutMs;
    submit.durable = true;
    submit.cancellable = true;
    submit.required_units = 8;
    submit.required_depth = 4;
    return {std::move(submit), once_declaration(kReadRecorded, "colab-peer-read", false), once_declaration(kCancelRecorded, "colab-peer-cancel", true)};
}

std::vector<celeritas::Operation> PeerChains::operations() {
    const auto question = [this](std::uint16_t number, const char* action) {
        return chain::own_operation(number, [this, action](celeritas::Request&& request, const celeritas::Reply& reply) { once(action, request, reply); });
    };
    return {chain::own_operation(chain::kColabJobSubmit, [this](celeritas::Request&& request, const celeritas::Reply& reply) { submit(request, reply); }),
            question(chain::kColabJobRead, kStatus), question(chain::kColabJobCancel, kCancel), question(chain::kColabJobCollect, kCollect)};
}

void PeerChains::stop_units(const portus::ChainKey& key) {
    std::lock_guard lock(mutex_);
    if (const auto found = cancels_.find(key); found != cancels_.end()) *found->second = true;
}

std::optional<portus::ChainContext> PeerChains::begin(const celeritas::Request& request, const celeritas::Reply& reply) const {
    const auto context = chain::context_of(request.params, reply);
    if (!context) return std::nullopt;
    if (!deps_.permitted(request.caller.service)) {
        refuse(reply, OwnError::forbidden);
        return std::nullopt;
    }
    if (!deps_.registered(chain::text_in(request.params, "site"))) {
        reject(reply, "colab_site_not_registered");
        return std::nullopt;
    }
    return context;
}

void PeerChains::submit(const celeritas::Request& request, const celeritas::Reply& reply) {
    if (!chain::only(request.params, {"ctx", "site", "job"}, reply)) return;
    const auto* wanted = request.params.find("job");
    const auto job = wanted != nullptr ? parse_submit(lapilli::json::parse(wanted->dump())) : std::nullopt;
    if (!job) return refuse(reply, OwnError::invalid_argument, "job is not what colab.peer.job.submit takes");
    const auto context = begin(request, reply);
    if (!context) return;
    const auto until = (std::min<std::int64_t>)(context->deadline_ms.value_or(INT64_MAX), deps_.now_ms() + kSubmitTimeoutMs);
    chain::start_chain(*deps_.chains, *deps_.carriage, request.caller.service, reply,
                       {kSubmitRecorded, 1, *context, portus::chain_request_digest(kSubmitRecorded, 1, request.params, {}),
                        [this, site = chain::text_in(request.params, "site"), job = *job, until](const portus::ChainKey& key) {
                            auto cancelled = std::make_shared<std::atomic<bool>>(false);
                            {
                                std::lock_guard lock(mutex_);
                                cancels_[key] = cancelled;
                            }
                            work_.start([this, key, site, job, until, cancelled](const std::atomic<bool>& stopping) {
                                follow(key, site, job, until, stopping, *cancelled);
                                std::lock_guard lock(mutex_);
                                cancels_.erase(key);
                            });
                        }});
}

void PeerChains::follow(const portus::ChainKey& key, const std::string& site, const Json& job, std::int64_t until_ms, const std::atomic<bool>& stopping, const std::atomic<bool>& cancelled) const {
    JobUnits units(*deps_.chains, key);
    const auto taken = deps_.ask(site, kSubmit, "", job);
    // The same request with the same idempotencyKey finds the job, should there be one.
    if (unverified(taken)) return units.refused({"site-unverified", true, {}}, UnitEffect::unknown);
    if (!taken.ok()) {
        const std::string error = error_of(taken);
        return units.refused({chain::kind_of(error, kPrefix, "refused"), error == "colab_site_busy" || error == "colab_not_ready", {}}, UnitEffect::none);
    }
    Json receipt = taken.value;
    const std::string id = fields::text_or_empty(receipt, "id");
    units.accepted(receipt);
    bool told = false;
    std::optional<std::int64_t> unknown_since;
    // When the time is over the chain says so itself; the job goes on.
    while (deps_.now_ms() < until_ms) {
        // It may have been done before the site was told.
        const bool stopped = told && fields::text(receipt, "stopReason") == "cancelled";
        units.show(receipt, stopped);
        const std::string phase = fields::text_or_empty(receipt, "phase");
        if (phase == "released") return units.ended(receipt, true, stopped);
        if (phase != "release_unknown") unknown_since.reset();
        else if (!unknown_since) unknown_since = deps_.now_ms();
        else if (deps_.now_ms() - *unknown_since >= deps_.release_wait.count()) return units.ended(receipt, false, false);
        // A site that does not answer now is asked again: the job is its own, and goes on.
        const bool tells = cancelled && !told;
        if (tells) told = deps_.ask(site, kCancel, id, Json::object()).ok();
        if (!(tells && told) && !chain::wait_for(stopping, deps_.look_every)) return;
        if (auto now = deps_.ask(site, kStatus, id, nullptr); now.ok()) receipt = std::move(now.value);
    }
}

void PeerChains::once(const char* action, const celeritas::Request& request, const celeritas::Reply& reply) {
    const std::string_view what = action;
    const bool collects = what == kCollect;
    if (!(collects ? chain::only(request.params, {"ctx", "site", "id", "name"}, reply) : chain::only(request.params, {"ctx", "site", "id"}, reply))) return;
    Json payload = Json::object();
    if (const auto* name = request.params.find("name")) payload["name"] = lapilli::json::parse(name->dump());
    if (!parse_collect(payload)) return refuse(reply, OwnError::invalid_argument, "name is no file's");
    const auto context = begin(request, reply);
    if (!context) return;
    const std::string id = chain::text_in(request.params, "id");
    if (!is_job_id(id)) return reject(reply, "colab_job_missing");
    const std::string site = chain::text_in(request.params, "site");
    const auto lease = places_.take(site);
    const std::string& caller = request.caller.service;
    if (!lease && !deps_.chains->known({caller, context->chain, context->call})) return refuse(reply, OwnError::busy);
    const auto recorded = what == kCancel ? kCancelRecorded : kReadRecorded;
    chain::start_chain(*deps_.chains, *deps_.carriage, caller, reply,
                       {recorded, 1, *context, portus::chain_request_digest(request.operation, 1, request.params, {}), [this, site, action, id, payload, lease](const portus::ChainKey& key) {
                            work_.start([this, key, site, action, id, payload, lease](const std::atomic<bool>&) { look(key, site, action, id, payload); });
                        }});
}

void PeerChains::look(const portus::ChainKey& key, const std::string& site, const char* action, const std::string& id, const Json& payload) const {
    chain::StepUnits units(*deps_.chains, key);
    const auto check = units.add("peer-check");
    units.done(check, UnitEffect::none);
    const auto call = units.add("site-call", {.after = check});
    const auto fail = [&](const portus::ChainProblem& problem, UnitEffect effect) {
        units.failed(call, problem, effect);
        units.end(UnitEffect::none);
    };
    const bool writes = std::string_view(action) == kCancel;
    const auto answer = deps_.ask(site, action, id, payload);
    if (unverified(answer)) return fail({"site-unverified", true, {}}, writes ? UnitEffect::unknown : UnitEffect::none);
    if (!answer.ok()) return fail({chain::kind_of(error_of(answer), kPrefix, "refused"), false, {}}, UnitEffect::none);
    Json value = answer.value;
    if (payload.contains("name")) {
        // Too large for a frame: it is fetched piece by piece under the name it gets here.
        try {
            const auto folder = std::make_shared<TempFolder>("excubitor-colab-file-");
            const std::string path = folder->file("artifact");
            lapilli::fs::write_file(lapilli::fs::from_utf8(path), answer.bytes);
            value["ref"] = deps_.files->hold(key.service, path, folder).ref;
        } catch (const std::exception&) {
            return fail({"file-not-kept", true, {}}, UnitEffect::none);
        }
    }
    units.done(call, writes ? UnitEffect::committed : UnitEffect::none);
    units.end(UnitEffect::none, chain_value(value));
}

} // namespace excubitor::colab
