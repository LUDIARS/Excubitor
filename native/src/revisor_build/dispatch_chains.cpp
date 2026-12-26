// Domain: federation
#include "revisor_build/dispatch_chains.hpp"

#include "chain/step_units.hpp"
#include "common/json_fields.hpp"
#include "revisor_build/exchange.hpp"

#include <algorithm>
#include <utility>

namespace excubitor::revisor_build {
namespace {

using chain::OwnError;
using portus::UnitEffect;

/** The number the ledger keeps. */
constexpr std::uint16_t kRecorded = 23;
constexpr std::int64_t kTimeoutMs = portus::kChainMaxMs;

void refuse(const celeritas::Reply& reply, OwnError error, const std::string& message = {}) { (void)reply.refuse(chain::own_refusal(error, message)); }

/** Nobody will know more later. */
bool is_final(const std::string& reason) { return reason == "expired_result_unknown" || reason == "build_execution_interrupted" || reason == "macos_peer_unavailable"; }

/** The request was never sent, by this chain or an earlier one: whoever sends it writes the receipt first. */
bool never_sent(const DispatchInput& input) {
    try {
        return !read_receipt(input.exchange, input.request_id);
    } catch (const std::exception&) {
        return false;
    }
}

/** Why the folder's files cannot be sent, as the HTTP route tells them apart. */
portus::ChainProblem problem_now() {
    try {
        throw;
    } catch (const BuildFileMissing&) {
        return {"build-request-or-input-missing", false, {}};
    } catch (const BuildError& error) {
        const std::string code = error.what();
        if (code.starts_with("invalid_build_") || code == "build_input_mismatch" || code == "build_inputs_too_large") return {"invalid-build-exchange-files", false, {}};
    } catch (const std::exception&) {
        // Told below.
    }
    return {"exchange-failed", true, {}};
}

/** `submit`, then `ingest` once the peer's result is there. */
class BuildUnits {
public:
    BuildUnits(chain::ServiceChains& chains, const portus::ChainKey& key) : units_(chains, key), submit_(units_.add("submit")) {}

    void begin_ingest() {
        units_.done(submit_, UnitEffect::committed);
        ingest_ = units_.add("ingest", {.after = submit_});
    }
    [[nodiscard]] bool ingesting() const { return !ingest_.empty(); }
    void fail(const portus::ChainProblem& problem, UnitEffect effect) {
        units_.failed(ingesting() ? ingest_ : submit_, problem, effect);
        units_.end(UnitEffect::none);
    }
    void done(const Json& reply) {
        const Json& verdict = reply["verdict"];
        units_.done(ingest_, UnitEffect::committed, chain::chain_value(Json{{"classification", verdict["classification"]}}));
        units_.end(UnitEffect::none, chain::chain_value(Json{{"operationId", reply["operationId"]}, {"verdict", verdict}}));
    }

private:
    chain::StepUnits units_;
    std::string submit_;
    std::string ingest_;
};

} // namespace

portus::ChainOperation dispatch_chain_declaration() {
    portus::ChainOperation out;
    out.operation = kRecorded;
    out.root_name = "revisor-build";
    out.timeout_ms = kTimeoutMs;
    out.durable = true;
    out.required_units = 3;
    out.required_depth = 2;
    return out;
}

celeritas::Operation DispatchChains::operation() {
    return chain::own_operation(chain::kBuildDispatch, [this](celeritas::Request&& request, const celeritas::Reply& reply) { dispatch(request, reply); });
}

void DispatchChains::dispatch(const celeritas::Request& request, const celeritas::Reply& reply) {
    if (!chain::only(request.params, {"ctx", "requestId"}, reply)) return;
    const auto context = chain::context_of(request.params, reply);
    if (!context) return;
    const std::string id = chain::text_in(request.params, "requestId");
    if (!is_request_id(id)) return refuse(reply, OwnError::invalid_argument, "requestId is not one of Revisor's");
    const std::string& caller = request.caller.service;
    if (!deps_.permitted(caller)) return refuse(reply, OwnError::forbidden);
    chain::OwnStart start{kRecorded, 1, *context, portus::chain_request_digest(kRecorded, 1, request.params, {}), [](const portus::ChainKey&) {}};
    // One that is there already is only read.
    if (!deps_.chains->known({caller, context->chain, context->call})) {
        const auto input = deps_.input(id);
        if (!input) return (void)reply.refuse(chain::own_refusal(OwnError::rejected, "revisor_build_exchange_not_configured", false));
        const auto lease = places_.take(id);
        if (!lease) return refuse(reply, OwnError::busy);
        const auto until = (std::min<std::int64_t>)(context->deadline_ms.value_or(INT64_MAX), deps_.builds.now_ms() + kTimeoutMs);
        start.run = [this, input = *input, lease, until](const portus::ChainKey& key) {
            work_.start([this, key, input, lease, until](const std::atomic<bool>& stopping) { follow(key, input, until, stopping); });
        };
    }
    chain::start_chain(*deps_.chains, *deps_.carriage, caller, reply, std::move(start));
}

void DispatchChains::follow(const portus::ChainKey& key, const DispatchInput& input, std::int64_t until_ms, const std::atomic<bool>& stopping) const {
    BuildUnits units(*deps_.chains, key);
    DispatchDeps builds = deps_.builds;
    builds.ingest = [&units, ingest = deps_.builds.ingest](const std::string& revisor, const std::string& exchange, const std::string& directory) {
        units.begin_ingest();
        return ingest(revisor, exchange, directory);
    };
    auto heard = deps_.builds.now_ms();
    try {
        // When the time is over the chain says so itself; the build goes on.
        while (deps_.builds.now_ms() < until_ms) {
            // It is sent the first time only: what may have arrived is asked for, never sent again.
            const Json reply = dispatch_build(input, builds);
            const std::string status = fields::text_or_empty(reply, "status");
            const std::string reason = fields::text_or_empty(reply, "reason");
            if (status == "ingested") return units.done(reply);
            if (status == "rejected") {
                if (!units.ingesting()) units.begin_ingest();
                return units.fail({"result-mismatch", false, {}}, UnitEffect::committed);
            }
            const bool sent = reply.contains("operationId") && reason != "macos_peer_unavailable";
            // The peer said so: what became of it is known.
            if (status == "failed") return units.fail({chain::kind_of(reason, "", "build-failed"), false, {}}, sent ? UnitEffect::committed : UnitEffect::none);
            if (status != "unknown") heard = deps_.builds.now_ms();
            else if (is_final(reason) || deps_.builds.now_ms() - heard >= deps_.silence.count()) return units.fail({is_final(reason) ? chain::kind_of(reason, "", "unreachable") : "unreachable", false, {}}, UnitEffect::unknown);
            if (!chain::wait_for(stopping, deps_.look_every)) return;
        }
    } catch (const std::exception& error) {
        const auto problem = units.ingesting() ? portus::ChainProblem{"ingest-failed", true, {}} : problem_now();
        deps_.log(50, "Revisor build request failed", Json{{"request", input.request_id}, {"kind", problem.kind}});
        units.fail(problem, !units.ingesting() && never_sent(input) ? UnitEffect::none : UnitEffect::unknown);
    }
}

} // namespace excubitor::revisor_build
