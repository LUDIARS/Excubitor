// Domain: service-chain
#include "chain/service_lifecycle.hpp"

#include "common/json_fields.hpp"

#include <lapilli/crypto.hpp>
#include <portus/json.hpp>

#include <algorithm>
#include <exception>
#include <utility>

namespace excubitor::chain {
namespace {

using lapilli::Json;

constexpr std::uint16_t kStart = 1;
constexpr std::uint16_t kRestart = 2;
constexpr std::uint16_t kStop = 3;
/** How long a silent supervisor is waited for before `stopping_` is looked at again. */
constexpr std::chrono::milliseconds kLook{1'000};

/** "git_hash" -> "gitHash": the supervisor writes its keys as the rest of its protocol does. */
std::string camel(const std::string& key) {
    std::string out;
    bool upper = false;
    for (const char c : key) {
        if (c == '_') {
            upper = true;
            continue;
        }
        out += upper && c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
        upper = false;
    }
    return out;
}

/** An object of the supervisor's as the chain's, one level deep. */
portus::Json chain_value(const Json& value) {
    Json out = Json::object();
    for (const auto& [key, field] : value.items()) out[camel(key)] = field;
    return portus::Json::parse(lapilli::json::stringify(out));
}

portus::UnitEffect effect_of(const Json& unit) {
    const std::string effect = fields::text_or_empty(unit, "effect");
    if (effect == "none") return portus::UnitEffect::none;
    if (effect == "committed") return portus::UnitEffect::committed;
    return effect == "partial" ? portus::UnitEffect::partial : portus::UnitEffect::unknown;
}

/** Why the whole failed when no unit did. The supervisor had not begun, but for the last two. */
struct Refusal {
    const char* code;
    portus::ChainProblem problem;
    portus::UnitEffect effect;
};
const Refusal kRefusals[] = {
    {"SERVICE_BUSY", {"service-busy", true, std::nullopt}, portus::UnitEffect::none},
    {"DAILY_UPDATE_ACTIVE", {"daily-update-active", true, std::nullopt}, portus::UnitEffect::none},
    {"SUPERVISOR_CLOSING", {"supervisor-unavailable", true, std::nullopt}, portus::UnitEffect::none},
    {"SUPERVISOR_START_FAILED", {"supervisor-unavailable", true, std::nullopt}, portus::UnitEffect::none},
    // The catalog changed between the check here and the supervisor's own.
    {"SERVICE_NOT_FOUND", {"catalog-changed", true, std::nullopt}, portus::UnitEffect::none},
    {"SERVICE_DISABLED", {"catalog-changed", true, std::nullopt}, portus::UnitEffect::none},
    // A supervisor from before version 2 refuses the request itself.
    {"INVALID_REQUEST", {"supervisor-outdated", false, std::nullopt}, portus::UnitEffect::none},
    {"INTERRUPTED", {"interrupted", false, std::nullopt}, portus::UnitEffect::unknown},
};
const Refusal kUnknownRefusal{"", {"supervisor-failed", false, std::nullopt}, portus::UnitEffect::unknown};

const Refusal& refusal_of(const Json& answer) {
    const Json* error = fields::member(answer, "error");
    const std::string code = error != nullptr ? fields::text_or_empty(*error, "code") : std::string();
    const auto* known = std::ranges::find_if(kRefusals, [&](const Refusal& each) { return code == each.code; });
    return known == std::end(kRefusals) ? kUnknownRefusal : *known;
}

/** The value of a service-operation, null in a refusal. */
const Json* operation_of(const Json& answer) {
    const Json* payload = fields::member(answer, "payload");
    return payload != nullptr && fields::text_or_empty(*payload, "kind") == "service-operation" ? fields::member(*payload, "value") : nullptr;
}

const Json* failed_unit(const Json* operation) {
    if (operation == nullptr) return nullptr;
    const Json& units = fields::list(*operation, "units");
    const auto found = std::ranges::find_if(units, [](const Json& unit) { return fields::text_or_empty(unit, "status") == "failed"; });
    return found == units.end() ? nullptr : &*found;
}

portus::ChainProblem problem_of(const Json& unit) {
    const Json* error = fields::member(unit, "error");
    if (error == nullptr) return {"unknown", false, std::nullopt};
    return {fields::text(*error, "kind").value_or("unknown"), fields::is_true(*error, "retryable"), std::nullopt};
}

portus::ChainOperation operation(std::uint16_t number, const char* root, std::int64_t timeout_ms, std::size_t units) {
    portus::ChainOperation out;
    out.operation = number;
    out.root_name = root;
    out.timeout_ms = timeout_ms;
    out.durable = true;
    out.required_units = units;
    out.required_depth = 2;
    return out;
}

} // namespace

std::vector<portus::ChainOperation> service_operations() {
    return {operation(kStart, "service-start", 2'400'000, 7), operation(kRestart, "service-restart", 2'400'000, 7), operation(kStop, "service-stop", 90'000, 3)};
}

std::uint16_t service_operation_of(const std::string& action) {
    return action == "start" ? kStart : action == "restart" ? kRestart : action == "stop" ? kStop : std::uint16_t{0};
}

void UnitMirror::apply(portus::ChainTree& tree, const Json& units, std::int64_t now_ms) {
    if (!detail_) return;
    for (const Json& unit : units) {
        const std::string name = fields::text_or_empty(unit, "name");
        const std::string status = fields::text_or_empty(unit, "status");
        auto found = std::ranges::find(units_, name, &Unit::name);
        if (found == units_.end()) {
            portus::UnitSpec spec;
            spec.name = name;
            if (!units_.empty()) spec.after = units_.back().id;
            const auto added = tree.add(unit_, spec, now_ms);
            // The chain ended before the work did (its deadline), or has no room: the rest has no place to go.
            if (added.change != portus::ChainChange::ok) return;
            units_.push_back({name, added.unit});
            found = std::prev(units_.end());
        }
        // Each of these says no when the unit is already there; the supervisor tells some things twice.
        if (status != "accepted" && status != "skipped") (void)tree.start(found->id, now_ms);
        if (status == "succeeded") {
            if (const Json* result = fields::member(unit, "result"); result != nullptr && result->is_object()) (void)tree.set_result(found->id, chain_value(*result));
            (void)tree.finish(found->id, now_ms, effect_of(unit));
        } else if (status == "failed") {
            (void)tree.fail(found->id, problem_of(unit), effect_of(unit), now_ms);
        }
    }
}

ServiceOutcome UnitMirror::outcome(const Json& answer) {
    const Json* value = operation_of(answer);
    ServiceOutcome out;
    out.changed = value != nullptr && fields::is_true(*value, "changed");
    out.ok = fields::text_or_empty(answer, "state") == "completed";
    if (out.ok) return out;
    const Json* failed = failed_unit(value);
    out.reason = failed != nullptr ? problem_of(*failed).kind : refusal_of(answer).problem.kind;
    return out;
}

void UnitMirror::finish(portus::ChainTree& tree, const Json& answer, std::int64_t now_ms) {
    const Json* value = operation_of(answer);
    if (value != nullptr) {
        apply(tree, fields::list(*value, "units"), now_ms);
        Json data = *value;
        data.erase("units");
        if (unit_ == key_.call) (void)tree.set_data(chain_value(data), now_ms);
        else (void)tree.set_result(unit_, chain_value(data));
    }
    const auto effect = value != nullptr && fields::is_true(*value, "changed") ? portus::UnitEffect::committed : portus::UnitEffect::none;
    const Json* failed = failed_unit(value);
    if (fields::text_or_empty(answer, "state") == "completed" || (failed != nullptr && detail_)) {
        (void)tree.finish(unit_, now_ms, effect);
    } else if (failed != nullptr) {
        (void)tree.fail(unit_, problem_of(*failed), effect_of(*failed), now_ms);
    } else {
        const Refusal& refusal = refusal_of(answer);
        (void)tree.fail(unit_, refusal.problem, refusal.effect, now_ms);
    }
}

ServiceChains::Run ServiceLifecycle::run(ServiceAction action) {
    return run([this, action = std::move(action)](const portus::ChainKey& key) { (void)follow(key, key.call, action); });
}

ServiceChains::Run ServiceLifecycle::run(std::function<void(const portus::ChainKey&)> work) {
    return [this, work = std::move(work)](const portus::ChainKey& key) {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        std::erase_if(workers_, [](Worker& worker) {
            if (!worker.done->load()) return false;
            worker.thread.join();
            return true;
        });
        auto done = std::make_shared<std::atomic<bool>>(false);
        workers_.push_back({std::thread([this, key, work, done] {
                                try {
                                    work(key);
                                } catch (const std::exception& error) {
                                    deps_.log(50, "chain: the work of a chain broke off", Json{{"chain", key.chain}, {"err", error.what()}});
                                }
                                *done = true;
                            }),
                            done});
    };
}

std::optional<ServiceOutcome> ServiceLifecycle::follow(const portus::ChainKey& key, const std::string& unit, const ServiceAction& action, bool detail) {
    UnitMirror mirror(key, unit, detail);
    const auto change = [&](const std::function<void(portus::ChainTree&, std::int64_t)>& work) { (void)chains_.change(key, work); };
    change([&](portus::ChainTree& tree, std::int64_t now_ms) { (void)tree.start(unit, now_ms); });

    local_control::UnitRequest request;
    request.operation_id = "chain-" + lapilli::crypto::sha256_hex(key.service + "\n" + key.chain + "\n" + unit);
    request.code = action.code;
    request.action = action.action;
    request.actor = action.actor;
    request.built = action.built;
    request.runtime = action.runtime;
    local_control::ClientOptions options;
    options.timeout = kLook;
    options.keep_waiting = [this] { return !stopping_.load(); };

    Json answer;
    // Something may be under way there.
    bool reached = false;
    std::string problem;
    for (int attempt = 0; answer.is_null() && attempt <= deps_.retries; ++attempt) {
        if (attempt > 0 && !pause(deps_.retry_delay)) return std::nullopt;
        try {
            answer = deps_.request(request, [&](const Json& units) {
                reached = true;
                change([&](portus::ChainTree& tree, std::int64_t now_ms) { mirror.apply(tree, units, now_ms); });
            }, options);
        } catch (const std::exception& error) {
            if (stopping_) return std::nullopt;
            problem = error.what();
            reached = reached || !problem.starts_with("connect ");
            if (!reached) break;
        }
    }
    ServiceOutcome out;
    if (answer.is_null()) {
        deps_.log(40, "chain: no answer from the supervisor", Json{{"code", action.code}, {"action", action.action}, {"err", problem}});
        out.changed = reached;
        out.reason = reached ? "interrupted" : "supervisor-unavailable";
        change([&](portus::ChainTree& tree, std::int64_t now_ms) {
            (void)tree.fail(unit, {out.reason, !reached, std::nullopt}, reached ? portus::UnitEffect::unknown : portus::UnitEffect::none, now_ms);
        });
    } else {
        out = UnitMirror::outcome(answer);
        change([&](portus::ChainTree& tree, std::int64_t now_ms) { mirror.finish(tree, answer, now_ms); });
    }
    deps_.done();
    return out;
}

bool ServiceLifecycle::pause(std::chrono::milliseconds time) {
    std::unique_lock lock(mutex_);
    return !wake_.wait_for(lock, time, [this] { return stopping_.load(); });
}

void ServiceLifecycle::stop() {
    std::list<Worker> workers;
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        workers.swap(workers_);
    }
    wake_.notify_all();
    for (auto& worker : workers) worker.thread.join();
}

} // namespace excubitor::chain
