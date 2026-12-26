// Domain: service-chain
#include "operations/operation_chains.hpp"

#include "common/json_fields.hpp"
#include "daily/daily_store.hpp"

#include <portus/chain_unit_id.hpp>
#include <portus/json.hpp>

#include <algorithm>
#include <chrono>
#include <string_view>
#include <thread>
#include <utility>

namespace excubitor::operations {
namespace {

using chain::ServiceChains;
using portus::UnitEffect;

/** An action as a chain. */
struct Kind {
    const char* action;
    std::uint16_t number;
    const char* root;
    std::int64_t timeout_ms;
    std::vector<const char*> units;
};
/** What service.start and service.restart make below a unit. */
constexpr std::size_t kControlUnits = 7;

const std::vector<Kind>& kinds() {
    // The times are the sums in spec/interface/operations.md.
    static const std::vector<Kind> kKinds{
        {"update", 6, "operation-update", 1'500'000, {"check", "fetch", "merge", "submodules"}},
        {"deploy", 7, "operation-deploy", 5'400'000, {"check", "fetch", "merge", "submodules", "install", "build", "restart"}},
        {"reflect", 8, "operation-reflect", 3'000'000, {"check", "build", "restart"}},
        {"start", 9, "operation-control", 2'460'000, {"control"}},
        {"stop", 9, "operation-control", 2'460'000, {"control"}},
        {"restart", 9, "operation-control", 2'460'000, {"control"}},
        {"stash", 10, "operation-stash", 480'000, {"stash"}},
        {"bootstrap", 11, "operation-bootstrap", 4'200'000, {"clone", "check", "setup", "start"}},
        {"data-export", 12, "operation-data", 1'080'000, {"check", "transfer"}},
        {"data-import", 12, "operation-data", 1'080'000, {"check", "transfer"}},
        {kConcordiaSiteAction, 13, "operation-concordia-site", 36'000, {"apply"}},
        {kBuildAction, 18, "revisor-build-run", 86'400'000, {"tests"}},
        {kServiceUpdateAction, 14, "service-update", 5'400'000, {"check", "fetch", "merge", "submodules", "install", "build", "restart"}},
    };
    return kKinds;
}

const Kind* kind_of(std::string_view action) {
    const auto found = std::ranges::find_if(kinds(), [&](const Kind& kind) { return action == kind.action; });
    return found == kinds().end() ? nullptr : &*found;
}

/** The units this very request has. */
std::vector<const char*> units_of(const NewOperation& given) {
    auto units = kind_of(given.action)->units;
    if (given.target.self) {
        // Its own restart is three things, one after the other.
        const auto restart = std::ranges::find(units, std::string_view(given.action == "restart" ? "control" : "restart"));
        if (restart != units.end()) units.insert(units.erase(restart), {"restart-backend", "restart-supervisor", "refresh-viewer"});
    }
    // A bootstrap may be told to leave the service stopped.
    const Json* bootstrap = fields::member(given.meta, "bootstrap");
    if (bootstrap != nullptr && fields::boolean(*bootstrap, "start") == false) std::erase(units, std::string_view("start"));
    if (given.requester_peer_id) units.insert(units.begin(), "authorize");
    for (const char* unit : {"install", "restart"}) {
        if (fields::boolean(given.meta, unit) == false) std::erase(units, std::string_view(unit));
    }
    return units;
}

/** Has the units of a start or a restart below it. */
bool controls(std::string_view unit) { return unit == "restart" || unit == "control" || unit == "start"; }

/** What a unit leaves when it ends well. */
UnitEffect effect_of(std::string_view unit) {
    static const std::vector<std::string_view> kChanging{"merge", "submodules", "install", "build", "stash", "clone", "setup", "transfer", "apply", "tests", "restart-backend", "restart-supervisor", "refresh-viewer"};
    return std::ranges::find(kChanging, unit) != kChanging.end() ? UnitEffect::committed : UnitEffect::none;
}

struct Failure {
    portus::ChainProblem problem;
    UnitEffect effect = UnitEffect::none;
};

/** Why a unit failed: its step says it where one unit has several ways to. */
Failure failure_of(std::string_view unit, std::string_view step) {
    struct Known {
        std::string_view name;
        Failure failure;
    };
    static const Known kSteps[] = {
        {"repo", {{"repo-not-found", false, {}}, UnitEffect::none}},
        {"dirty_check", {{"dirty-worktree", false, {}}, UnitEffect::none}},
        {"branch", {{"detached-head", false, {}}, UnitEffect::none}},
        {"mesh_source", {{"mesh-source-unavailable", false, {}}, UnitEffect::none}},
        {"mesh_branch", {{"mesh-source-unavailable", false, {}}, UnitEffect::none}},
        {"mesh_approval", {{"bundle-refused", false, {}}, UnitEffect::none}},
        {"mesh_verify", {{"bundle-refused", false, {}}, UnitEffect::none}},
        {"mesh_import", {{"bundle-refused", false, {}}, UnitEffect::none}},
        {"fetch", {{"fetch-failed", true, {}}, UnitEffect::none}},
        {"restart_requested", {{"restart-refused", true, {}}, UnitEffect::none}},
        {"stash_verify", {{"left-over", false, {}}, UnitEffect::committed}},
    };
    static const Known kUnits[] = {
        {"authorize", {{"unauthorized", false, {}}, UnitEffect::none}},
        {"check", {{"precondition-failed", false, {}}, UnitEffect::none}},
        {"fetch", {{"fetch-failed", true, {}}, UnitEffect::none}},
        {"merge", {{"not-fast-forward", false, {}}, UnitEffect::none}},
        {"submodules", {{"submodules-failed", true, {}}, UnitEffect::partial}},
        {"install", {{"install-failed", false, {}}, UnitEffect::partial}},
        {"build", {{"build-failed", false, {}}, UnitEffect::partial}},
        {"stash", {{"stash-unconfirmed", false, {}}, UnitEffect::unknown}},
        {"tests", {{"tests-not-run", false, {}}, UnitEffect::partial}},
        {"clone", {{"clone-failed", false, {}}, UnitEffect::partial}},
        {"setup", {{"script-failed", false, {}}, UnitEffect::unknown}},
        {"transfer", {{"script-failed", false, {}}, UnitEffect::unknown}},
        {"apply", {{"not-applied", false, {}}, UnitEffect::unknown}},
        {"restart-backend", {{"version-mismatch", false, {}}, UnitEffect::committed}},
        {"restart-supervisor", {{"supervisor-not-ready", false, {}}, UnitEffect::unknown}},
        {"refresh-viewer", {{"viewer-not-refreshed", false, {}}, UnitEffect::unknown}},
    };
    const auto by_step = std::ranges::find(kSteps, step, &Known::name);
    if (by_step != std::end(kSteps)) return by_step->failure;
    const auto by_unit = std::ranges::find(kUnits, unit, &Known::name);
    return by_unit != std::end(kUnits) ? by_unit->failure : Failure{{"failed", false, {}}, UnitEffect::unknown};
}

portus::Json value_of(const Json& value) { return portus::Json::parse(lapilli::json::stringify(value)); }

/** The chain an operation was asked with. */
std::optional<portus::ChainKey> key_of(const Record& operation) {
    const Json* key = fields::member(operation.meta, kChainMeta);
    if (key == nullptr || !key->is_object()) return std::nullopt;
    return portus::ChainKey{fields::text_or_empty(*key, "service"), fields::text_or_empty(*key, "chain"), fields::text_or_empty(*key, "call")};
}

/** One chain's units while its work is done elsewhere. Used by one thread at a time. */
class ChainProgress final : public Follower {
public:
    ChainProgress(const OperationChainsDeps& deps, portus::ChainKey key, Json data) : deps_(deps), key_(std::move(key)), data_(std::move(data)) {}

    /** The chain as the last process left it: at the unit that runs. False: there is nothing to go on with. */
    [[nodiscard]] bool resume() {
        change([&](portus::ChainTree& tree, std::int64_t) {
            if (tree.finished()) return;
            const auto envelope = tree.envelope();
            if (envelope.data) data_ = lapilli::json::parse(envelope.data->dump());
            // Their names are in the order they were added.
            std::vector<const portus::ChainUnit*> own;
            for (const auto& unit : envelope.trace) {
                if (unit.unit != key_.call && portus::chain_unit_parent(unit.unit) == key_.call) own.push_back(&unit);
            }
            std::ranges::sort(own, [](const portus::ChainUnit* a, const portus::ChainUnit* b) { return portus::chain_unit_before(a->unit, b->unit); });
            for (const auto* unit : own) {
                units_.push_back({unit->name, unit->unit});
                if (unit->status != portus::UnitStatus::accepted) at_ = std::ssize(units_) - 1;
                left_ = unit->status != portus::UnitStatus::running && left_;
            }
        });
        return at_ >= 0;
    }

    /** All units at once, so that one that failed leaves the later ones `skipped`. */
    void plan(const std::vector<const char*>& units) {
        change([&](portus::ChainTree& tree, std::int64_t now_ms) {
            (void)tree.start(key_.call, now_ms);
            for (const char* name : units) {
                portus::UnitSpec spec;
                spec.name = name;
                if (!units_.empty()) spec.after = units_.back().id;
                const auto added = tree.add(key_.call, spec, now_ms);
                if (added.change != portus::ChainChange::ok) return;
                units_.push_back({name, added.unit});
            }
            (void)tree.set_data(value_of(data_), now_ms);
        });
    }

    void enter(const std::string& unit) override {
        const auto wanted = std::ranges::find(units_, unit, &Unit::name) - units_.begin();
        if (static_cast<std::size_t>(wanted) == units_.size()) return;
        change([&](portus::ChainTree& tree, std::int64_t now_ms) {
            while (at_ < wanted) {
                leave(tree, now_ms);
                ++at_;
                if (at_ < wanted) {
                    // Nothing was to be done in it.
                    (void)tree.start(id(), now_ms);
                    (void)tree.finish(id(), now_ms, UnitEffect::none);
                    left_ = true;
                } else {
                    (void)tree.start(id(), now_ms);
                    left_ = false;
                }
            }
        });
    }

    void result(const std::string& key, Json value) override {
        if (key == "gitHash") data_["gitHash"] = value;
        result_[key] = std::move(value);
    }

    void step(const StepResult& step) override {
        if (at_ < 0 || left_) return;
        const std::string& unit = units_[static_cast<std::size_t>(at_)].name;
        if (unit == "install" || unit == "build") result_["outputTail"] = step.detail;
        if (!step.ok) failed_ = failure_of(unit, step.step);
        // Nobody could say yes or no: that is no refusal.
        if (failed_ && unit == "authorize" && (step.detail == "authorization_check_failed" || step.detail.starts_with("requester_unreachable"))) failed_->problem = {"authority-unavailable", true, {}};
    }

    void begin_part(const std::string& name, const std::string& key) override {
        part_.clear();
        if (at_ < 0 || left_) return;
        change([&](portus::ChainTree& tree, std::int64_t now_ms) {
            // What finds no room is left out: the unit's own result still says how it went.
            if (tree.units_left() == 0) return;
            part_ = tree.add(id(), {.name = name, .key = key, .after = {}, .required = false, .start = true, .req = {}}, now_ms).unit;
        });
    }
    void end_part(const Json& result, const std::string& problem) override {
        if (part_.empty()) return;
        change([&](portus::ChainTree& tree, std::int64_t now_ms) {
            (void)tree.set_result(part_, value_of(result));
            if (problem.empty()) (void)tree.finish(part_, now_ms, UnitEffect::none);
            else (void)tree.fail(part_, {problem, false, {}}, UnitEffect::none, now_ms);
        });
        part_.clear();
    }

    std::optional<StepResult> control(const update::Control& control) override {
        if (at_ < 0 || left_) return std::nullopt;
        const auto outcome = deps_.lifecycle->follow(key_, id(), {control.code, control.action, control.built, control.actor});
        // stop() came first: the unit ends as `interrupted` after the next start.
        left_ = true;
        if (!outcome) return StepResult{control.action, false, "Excubitor が止まるため、結果を待ちませんでした"};
        return StepResult{control.action, outcome->ok, outcome->ok ? "supervisor: ok" : "supervisor: " + outcome->reason};
    }

    void end(const Outcome& outcome) override {
        change([&](portus::ChainTree& tree, std::int64_t now_ms) {
            if (outcome.error && !failed_ && !left_) {
                const std::string unit = at_ < 0 ? std::string() : units_[static_cast<std::size_t>(at_)].name;
                failed_ = failure_of(unit, "");
            }
            if (at_ >= 0) leave(tree, now_ms);
            if (!outcome.error) {
                // What was not needed: a service that does not run is not restarted.
                for (auto next = static_cast<std::size_t>(at_ + 1); next < units_.size(); ++next) {
                    (void)tree.start(units_[next].id, now_ms);
                    (void)tree.finish(units_[next].id, now_ms, UnitEffect::none);
                }
            }
            (void)tree.set_data(value_of(data_), now_ms);
            // Without a unit that says why, the root does.
            if (outcome.error && at_ < 0) (void)tree.fail(key_.call, {"failed", false, std::nullopt}, UnitEffect::none, now_ms);
            else (void)tree.finish(key_.call, now_ms, UnitEffect::none);
        });
    }

private:
    struct Unit {
        std::string name;
        std::string id;
    };
    [[nodiscard]] const std::string& id() const { return units_[static_cast<std::size_t>(at_)].id; }
    void change(const std::function<void(portus::ChainTree&, std::int64_t)>& work) const { (void)deps_.chains->change(key_, work); }

    /** Ends the unit under way, if one still is. */
    void leave(portus::ChainTree& tree, std::int64_t now_ms) {
        if (at_ < 0 || left_) return;
        left_ = true;
        if (!result_.empty()) (void)tree.set_result(id(), value_of(result_));
        result_ = Json::object();
        if (failed_) (void)tree.fail(id(), failed_->problem, failed_->effect, now_ms);
        else (void)tree.finish(id(), now_ms, effect_of(units_[static_cast<std::size_t>(at_)].name));
    }

    const OperationChainsDeps& deps_;
    const portus::ChainKey key_;
    Json data_;
    std::vector<Unit> units_;
    /** The unit under way; -1 before the first. */
    std::ptrdiff_t at_ = -1;
    /** It has ended. */
    bool left_ = true;
    Json result_ = Json::object();
    std::optional<Failure> failed_;
    /** begin_part(): the unit below the one under way; empty for none. */
    std::string part_;
};

} // namespace

std::vector<portus::ChainOperation> operation_chain_declarations() {
    std::vector<portus::ChainOperation> out;
    for (const Kind& kind : kinds()) {
        if (std::ranges::find(out, kind.number, &portus::ChainOperation::operation) != out.end()) continue;
        portus::ChainOperation operation;
        operation.operation = kind.number;
        operation.root_name = kind.root;
        operation.timeout_ms = kind.timeout_ms;
        operation.durable = true;
        const bool nested = std::ranges::any_of(kind.units, controls);
        // One more for `authorize`, which another site's request has.
        operation.required_units = 2 + kind.units.size() + (nested ? kControlUnits : 0);
        operation.required_depth = nested ? 3 : 2;
        out.push_back(std::move(operation));
    }
    return out;
}

std::uint16_t chain_operation_of(const std::string& action) {
    const Kind* kind = kind_of(action);
    return kind == nullptr ? std::uint16_t{0} : kind->number;
}

std::int64_t chain_timeout_ms_of(const std::string& action) {
    const Kind* kind = kind_of(action);
    return kind == nullptr ? 0 : kind->timeout_ms;
}

Prepared prepare_service_update(const std::string& code, const std::string& actor, const update::ApplyOptions& options, const AcceptDeps& deps) {
    Prepared out;
    NewOperation& given = out.operation;
    given.id = deps.new_id();
    given.requested_by = "local";
    given.target.code = code;
    given.action = kServiceUpdateAction;
    given.source = "origin";
    given.meta = Json{{"actor", actor}, {"install", options.install}, {"restart", options.restart}};
    given.now_ms = deps.now_ms();
    return out;
}

std::optional<Rejection> OperationChains::busy(const Prepared& prepared) const {
    const bool daily = deps_.accept.database->with([](db::Database& db) { return daily::DailyStore(db).active_run().has_value(); });
    if (daily) return Rejection{409, "daily_update_active", "the daily update is under way"};
    Record record;
    record.target = prepared.operation.target;
    record.action = prepared.operation.action;
    record.meta = prepared.operation.meta;
    if (deps_.slots->has_room(deps_.occupies(record))) return std::nullopt;
    return Rejection{409, "operation_busy", "another operation is under way on this service, on its checkout or on the whole site"};
}

ServiceChains::Run OperationChains::run(Prepared prepared, Requester requester) {
    return [this, asked = std::move(prepared), requester = std::move(requester)](const portus::ChainKey& key) {
        Prepared prepared = asked;
        prepared.operation.meta[kChainMeta] = Json{{"service", key.service}, {"chain", key.chain}, {"call", key.call}};
        const NewOperation& given = prepared.operation;
        const auto progress = std::make_shared<ChainProgress>(
            deps_, key, Json{{"id", given.id}, {"target", given.target.json()}, {"action", given.action}, {"source", given.source}, {"gitHash", nullptr}});
        progress->plan(units_of(given));
        {
            std::lock_guard lock(mutex_);
            followers_[given.id] = progress;
        }
        try {
            (void)enqueue(prepared, requester, deps_.accept);
        } catch (const std::exception& error) {
            deps_.log(50, "chain: an operation could not be put into the queue", Json{{"id", given.id}, {"err", error.what()}});
            (void)follower(given.id);
            progress->end(Outcome::failed("unexpected"));
        }
    };
}

bool OperationChains::goes_on(const portus::ChainRecord& chain, OperationStore& store) {
    const auto* id = chain.envelope.data ? chain.envelope.data->find("id") : nullptr;
    if (id == nullptr || !id->is_string() || std::ranges::none_of(kinds(), [&](const Kind& kind) { return kind.number == chain.operation; })) return false;
    const auto row = store.get(id->as_string());
    return row && row->status == "restarting" && key_of(*row) == chain.key;
}

std::shared_ptr<Follower> OperationChains::resumed(const Record& operation, const std::atomic<bool>& stopping) const {
    const auto key = key_of(operation);
    if (!key) return nullptr;
    // The ledger may still be the last process's for a moment.
    constexpr std::chrono::seconds kPatience{30};
    const auto until = std::chrono::steady_clock::now() + kPatience;
    while (!deps_.chains->available() && !stopping && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    auto progress = std::make_shared<ChainProgress>(deps_, *key, Json::object());
    return progress->resume() ? progress : nullptr;
}

std::shared_ptr<Follower> OperationChains::follower(const std::string& id) {
    std::lock_guard lock(mutex_);
    const auto found = followers_.find(id);
    if (found == followers_.end()) return nullptr;
    auto out = std::move(found->second);
    followers_.erase(found);
    return out;
}

} // namespace excubitor::operations
