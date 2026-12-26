// Domain: secrets
#include "vault/secret_chains.hpp"

#include "vault/vault_source.hpp"

#include <algorithm>
#include <utility>

namespace excubitor::vault {
namespace {

using portus::UnitEffect;

/** The number and the version the ledger keeps. */
constexpr std::uint16_t kRecorded = 15;
constexpr int kMostAtOnce = 2;
constexpr const char* kScope = "secret:read";

portus::Json value_of(const Json& value) { return portus::Json::parse(lapilli::json::stringify(value)); }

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

/** The units of one request, written as they come. */
class Units {
public:
    Units(chain::ServiceChains& chains, const portus::ChainKey& key) : chains_(chains), key_(key) {
        chains_.change(key_, [&](portus::ChainTree& tree, std::int64_t now_ms) { (void)tree.start(key_.call, now_ms); });
    }
    void begin(const char* name) {
        chains_.change(key_, [&](portus::ChainTree& tree, std::int64_t now_ms) {
            portus::UnitSpec spec;
            spec.name = name;
            spec.after = unit_;
            spec.start = true;
            unit_ = tree.add(key_.call, spec, now_ms).unit;
        });
    }
    void done(const Json& result) {
        chains_.change(key_, [&](portus::ChainTree& tree, std::int64_t now_ms) {
            (void)tree.set_result(unit_, value_of(result));
            (void)tree.finish(unit_, now_ms, UnitEffect::none);
        });
    }
    void failed(const Failure& failure) {
        chains_.change(key_, [&](portus::ChainTree& tree, std::int64_t now_ms) {
            (void)tree.fail(unit_, failure.problem, failure.effect, now_ms);
            (void)tree.finish(key_.call, now_ms, UnitEffect::none);
        });
    }
    /** The units went well, and yet there is nothing to give. */
    void refused(const char* kind) {
        chains_.change(key_, [&](portus::ChainTree& tree, std::int64_t now_ms) { (void)tree.fail(key_.call, {kind, false, {}}, UnitEffect::none, now_ms); });
    }
    void give(const Json& secrets) {
        chains_.change(key_, [&](portus::ChainTree& tree, std::int64_t now_ms) {
            const Json data{{"secrets", secrets}, {"project_id", nullptr}, {"environment", nullptr}, {"source", "vault"}};
            if (tree.set_data(value_of(data), now_ms) == portus::ChainChange::ok) (void)tree.finish(key_.call, now_ms, UnitEffect::none);
            else (void)tree.fail(key_.call, {"values-too-large", false, {}}, UnitEffect::none, now_ms);
        });
    }

private:
    chain::ServiceChains& chains_;
    const portus::ChainKey& key_;
    std::string unit_;
};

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

SecretChains::Lease SecretChains::take(const std::string& service) const {
    std::lock_guard lock(places_->mutex);
    int& active = places_->active[service];
    if (active == kMostAtOnce) return nullptr;
    ++active;
    return Lease(places_.get(), [places = places_, service](void*) {
        std::lock_guard back(places->mutex);
        if (--places->active[service] == 0) places->active.erase(service);
    });
}

std::optional<chain::ServiceChains::Run> SecretChains::run(SecretRequest request) {
    auto lease = take(request.service);
    if (!lease) return std::nullopt;
    return [this, request = std::move(request), lease = std::move(lease)](const portus::ChainKey& key) {
        work_.start([this, request, key, lease](const std::atomic<bool>&) { resolve(key, request); });
    };
}

void SecretChains::resolve(const portus::ChainKey& key, const SecretRequest& request) const {
    const auto log_failure = [&](const std::string& kind) { deps_.log(40, "resolve failed", Json{{"service", request.service}, {"code", kind}}); };
    Units units(*deps_.chains, key);
    Json values;
    const char* otherwise = "vault-unreadable";
    try {
        units.begin("vault-read");
        auto found = deps_.vault->with([&](Vault& own) { return look_up(request.service, own); });
        const bool here = !found.source_peer_id && !found.env.empty();
        units.done(Json{{"bound", here}, {"source", here ? "local" : found.source_peer_id ? "head-office" : "none"}});
        values = std::move(found.env);
        if (found.source_peer_id) {
            otherwise = "source-unavailable";
            units.begin("source-fetch");
            if (!deps_.source) throw SourceError(SourceError::kPeerUnavailable, "vault_source_not_available_here");
            auto sourced = deps_.source(*deps_.vault, request.service, deps_.cache_allowed(request.service), *found.source_peer_id);
            values = std::move(sourced.env);
            units.done(Json{{"origin", sourced.from_cache ? "cache" : "head-office"}, {"count", values.size()}});
        }
    } catch (const std::exception&) {
        const Failure failure = failure_now(otherwise);
        log_failure(failure.problem.kind);
        return units.failed(failure);
    }
    const auto refuse = [&](const char* kind) {
        log_failure(kind);
        units.refused(kind);
    };
    if (values.empty()) return refuse("no-mapping");
    if (!std::ranges::all_of(request.keys, [&](const std::string& name) { return values.contains(name); })) return refuse("keys-not-bound");
    Json chosen = Json::object();
    for (const auto& [name, value] : values.items()) {
        if (request.keys.empty() || std::ranges::find(request.keys, name) != request.keys.end()) chosen[name] = value;
    }
    deps_.log(30, "resolved secrets", Json{{"service", request.service}, {"count", chosen.size()}});
    units.give(chosen);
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
