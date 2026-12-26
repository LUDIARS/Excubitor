// Domain: secrets
#include "vault/secret_chains.hpp"

#include "chain/step_units.hpp"
#include "vault/vault_source.hpp"

#include <algorithm>
#include <utility>

namespace excubitor::vault {
namespace {

using portus::UnitEffect;

/** The number and the version the ledger keeps. */
constexpr std::uint16_t kRecorded = 15;
constexpr const char* kScope = "secret:read";

struct Failure {
    portus::ChainProblem problem;
    UnitEffect effect = UnitEffect::none;
};

/** The failure under way. `otherwise`: for what has no kind of its own. */
Failure failure_now(const char* otherwise) {
    try {
        throw;
    } catch (const MissingValuesError&) {
        return {{"value-not-set", false, {}}};
    } catch (const SourceError& error) {
        return {{error.kind, error.kind == SourceError::kUnavailable, {}}, error.dropped ? UnitEffect::committed : UnitEffect::none};
    } catch (const std::exception&) {
        return {{otherwise, false, {}}};
    }
}

/** {"ctx": …, "keys": [...]}; nullopt: something else. */
std::optional<std::vector<std::string>> keys_of(const portus::Json& params) {
    std::vector<std::string> out;
    for (const auto& [name, value] : params.members()) {
        if (name == "ctx") continue;
        if (name != "keys" || !value.is_array()) return std::nullopt;
        for (const auto& key : value.items()) {
            if (!key.is_string()) return std::nullopt;
            out.push_back(key.as_string());
        }
    }
    return out;
}

} // namespace

portus::ChainOperation secret_chain_declaration() {
    portus::ChainOperation out;
    out.operation = kRecorded;
    out.root_name = "secret-resolve";
    // The head office is asked for eight seconds at most, and the callers wait for ten.
    out.timeout_ms = 9'000;
    out.retain_ms = 60'000;
    out.durable = true;
    out.status_only = true;
    out.required_units = 3;
    out.required_depth = 2;
    return out;
}

std::optional<chain::ServiceChains::Run> SecretChains::run(SecretRequest request) {
    auto lease = places_.take(request.service);
    if (!lease) return std::nullopt;
    return [this, request = std::move(request), lease = std::move(lease)](const portus::ChainKey& key) {
        work_.start([this, request, key, lease](const std::atomic<bool>&) { resolve(key, request); });
    };
}

void SecretChains::resolve(const portus::ChainKey& key, const SecretRequest& request) const {
    const auto log_failure = [&](const std::string& kind) { deps_.log(40, "resolve failed", Json{{"service", request.service}, {"code", kind}}); };
    chain::StepUnits units(*deps_.chains, key);
    std::string unit;
    Json values;
    const char* otherwise = "vault-unreadable";
    try {
        unit = units.add("vault-read");
        auto found = deps_.vault->with([&](Vault& own) { return look_up(request.service, own); });
        const bool here = !found.source_peer_id && !found.env.empty();
        units.done(unit, UnitEffect::none, chain::chain_value(Json{{"bound", here}, {"source", here ? "local" : found.source_peer_id ? "head-office" : "none"}}));
        values = std::move(found.env);
        if (found.source_peer_id) {
            otherwise = "source-unavailable";
            unit = units.add("source-fetch", {.after = unit});
            if (!deps_.source) throw SourceError(SourceError::kPeerUnavailable, "vault_source_not_available_here");
            auto sourced = deps_.source(*deps_.vault, request.service, deps_.cache_allowed(request.service), *found.source_peer_id);
            values = std::move(sourced.env);
            units.done(unit, UnitEffect::none, chain::chain_value(Json{{"origin", sourced.from_cache ? "cache" : "head-office"}, {"count", values.size()}}));
        }
    } catch (const std::exception&) {
        const Failure failure = failure_now(otherwise);
        log_failure(failure.problem.kind);
        units.failed(unit, failure.problem, failure.effect);
        return units.end(UnitEffect::none);
    }
    const auto refuse = [&](const char* kind) {
        log_failure(kind);
        units.end_failed(kind);
    };
    if (values.empty()) return refuse("no-mapping");
    if (!std::ranges::all_of(request.keys, [&](const std::string& name) { return values.contains(name); })) return refuse("keys-not-bound");
    Json chosen = Json::object();
    for (const auto& [name, value] : values.items()) {
        if (request.keys.empty() || std::ranges::find(request.keys, name) != request.keys.end()) chosen[name] = value;
    }
    deps_.log(30, "resolved secrets", Json{{"service", request.service}, {"count", chosen.size()}});
    units.end(UnitEffect::none, chain::chain_value(Json{{"secrets", chosen}, {"project_id", nullptr}, {"environment", nullptr}, {"source", "vault"}}));
}

celeritas::Operation SecretChains::operation(chain::NodeChains& carriage, std::function<bool(const std::string&, const std::string&)> has_scope) {
    return chain::own_operation(chain::kSecretsResolve, [this, &carriage, has_scope = std::move(has_scope)](celeritas::Request&& request, const celeritas::Reply& reply) {
        const auto refuse = [&reply](chain::OwnError error, const std::string& message = {}) { (void)reply.refuse(chain::own_refusal(error, message)); };
        const std::string& caller = request.caller.service;
        const auto* ctx = request.params.find("ctx");
        const auto context = portus::parse_chain_context(ctx != nullptr ? *ctx : portus::Json());
        const auto keys = keys_of(request.params);
        if (!context.value) return refuse(chain::OwnError::invalid_argument, context.problem);
        if (!keys) return refuse(chain::OwnError::invalid_argument, "params has more than ctx and keys");
        if (!has_scope(caller, kScope)) return refuse(chain::OwnError::forbidden);
        const auto digest = portus::chain_request_digest(kRecorded, 1, request.params, {});
        const bool again = deps_.chains->known({caller, context.value->chain, context.value->call});
        auto work = run({caller, *keys});
        if (!work && !again) return refuse(chain::OwnError::busy);
        // One that is there already does not run again.
        if (!work) work = [](const portus::ChainKey&) {};
        chain::start_chain(*deps_.chains, carriage, caller, reply, {kRecorded, 1, *context.value, digest, std::move(*work)});
    });
}

} // namespace excubitor::vault
