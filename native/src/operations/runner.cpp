// Domain: federation
#include "operations/runner.hpp"

#include "common/json_fields.hpp"
#include "daily/daily_store.hpp"

#include <algorithm>
#include <set>

namespace excubitor::operations {

std::optional<StepResult> Job::record_all(const std::vector<StepResult>& steps) const {
    for (const auto& step : steps) {
        record(step);
        if (!step.ok) return step;
    }
    return std::nullopt;
}

Outcome Outcome::failed_at(const StepResult& step) { return failed(step.step + ": " + (step.detail.empty() ? "failed" : step.detail)); }

OperationRunner::~OperationRunner() {
    stopping_ = true;
    {
        std::lock_guard lock(mutex_);
        changed_.notify_all();
    }
    if (thread_.joinable()) thread_.join();
    for (auto& worker : workers_) worker.thread.join();
}

void OperationRunner::start(const std::optional<std::string>& boot_hash) {
    const auto interrupted = [this](const std::string& id, const std::string& why) {
        deps_.store->append_step(id, {"interrupted", false, why});
        deps_.store->finish(id, "interrupted: " + why, deps_.now_ms());
    };
    for (const auto& operation : deps_.store->with_status("running")) interrupted(operation.id, "実行中に Excubitor が止まった");
    // The chain it was asked with ended with the process, so no one waits for it any more.
    for (const auto& operation : deps_.store->with_status("queued")) {
        if (fields::member(operation.meta, kChainMeta) != nullptr) interrupted(operation.id, "始める前に Excubitor が止まった");
    }
    std::lock_guard lock(mutex_);
    busy_ = true;
    thread_ = std::thread([this, boot_hash] { loop(boot_hash); });
}

void OperationRunner::wake() {
    std::lock_guard lock(mutex_);
    woken_ = true;
    changed_.notify_all();
}

void OperationRunner::idle() {
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this] { return ended_ || (!busy_ && !woken_ && running_ == 0); });
}

bool OperationRunner::stop(std::chrono::milliseconds grace) {
    stopping_ = true;
    deps_.permits->clear();
    std::unique_lock lock(mutex_);
    changed_.notify_all();
    if (!thread_.joinable()) return true;
    return changed_.wait_for(lock, grace, [this] { return ended_ && running_ == 0; });
}

void OperationRunner::loop(const std::optional<std::string>& boot_hash) {
    const auto guarded = [this](const char* message, const auto& work) {
        try {
            work();
        } catch (const std::exception& error) {
            deps_.log(50, message, Json{{"err", error.what()}});
        }
    };
    guarded("self-service recovery failed", [&] { settle_restarts(boot_hash); });
    while (!stopping_) {
        guarded("operation runner failed", [this] { dispatch(); });
        std::unique_lock lock(mutex_);
        busy_ = false;
        changed_.notify_all();
        const auto due = [this] { return stopping_ || woken_; };
        if (retry_at_) changed_.wait_until(lock, *retry_at_, due);
        else changed_.wait(lock, due);
        woken_ = false;
        retry_at_.reset();
        busy_ = true;
    }
    std::lock_guard lock(mutex_);
    ended_ = true;
    busy_ = false;
    changed_.notify_all();
}

void OperationRunner::dispatch() {
    std::list<Worker> over;
    bool go_on = false;
    {
        std::lock_guard lock(mutex_);
        for (auto at = workers_.begin(); at != workers_.end();) {
            const auto next = std::next(at);
            if (at->done->load()) over.splice(over.end(), workers_, at);
            at = next;
        }
        go_on = !handed_over_;
    }
    for (auto& worker : over) worker.thread.join();
    if (!go_on) return;
    const auto retry = [this](std::chrono::milliseconds wait) {
        std::lock_guard lock(mutex_);
        retry_at_ = std::chrono::steady_clock::now() + wait;
    };
    // What a request that has to wait keeps from the later ones.
    std::set<std::string> held;
    for (const auto& operation : deps_.store->with_status("queued")) {
        if (stopping_) return;
        const auto wanted = deps_.occupies(operation);
        const bool passes = std::ranges::none_of(wanted.keys, [&](const std::string& key) { return held.contains(key); });
        auto lease = passes ? deps_.slots->take(wanted) : nullptr;
        if (!lease) {
            held.insert(wanted.keys.begin(), wanted.keys.end());
            retry(deps_.blocked_retry);
            if (wanted.alone) return;
            continue;
        }
        if (!begin(operation, std::move(lease))) {
            deps_.log(30, "operation deferred while daily update is active", Json{{"id", operation.id}, {"retry_ms", deps_.daily_retry.count()}});
            retry(deps_.daily_retry);
            return;
        }
    }
}

bool OperationRunner::begin(const Record& operation, update::WorkSlots::Lease lease) {
    const std::string id = operation.id;
    const auto daily = [this](const auto& work) { return deps_.database->with([&](db::Database& db) { return work(daily::DailyStore(db)); }); };
    if (!daily([&](daily::DailyStore store) { return store.begin_manual_update(id); })) return false;
    struct Held {
        Held(std::function<void()> on_end, update::WorkSlots::Lease place) : release(std::move(on_end)), lease(std::move(place)) {}
        Held(const Held&) = delete;
        Held& operator=(const Held&) = delete;
        std::function<void()> release;
        update::WorkSlots::Lease lease;
        ~Held() {
            try {
                release();
            } catch (const std::exception&) {
                // The supervisor clears a slot left behind at its next boot.
            }
        }
    };
    const auto release = [this, daily, id] {
        // Gone too when the request was not allowed to run.
        (void)deps_.site_tokens->take(id);
        daily([&](daily::DailyStore store) { store.end_manual_update(id); return true; });
    };
    auto held = std::make_shared<Held>(release, std::move(lease));
    deps_.store->mark_running(id, deps_.now_ms());
    deps_.log(30, "operation started",
              Json{{"id", id}, {"target", operation.target.json()}, {"action", operation.action}, {"by", operation.requested_by}});
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::lock_guard lock(mutex_);
    ++running_;
    workers_.push_back({std::thread([this, operation, held = std::move(held), done]() mutable {
                            const auto tell = run(operation);
                            // First its place: who hears of the end may ask for the next at once.
                            held.reset();
                            tell();
                            *done = true;
                            std::lock_guard ended(mutex_);
                            --running_;
                            woken_ = true;
                            changed_.notify_all();
                        }),
                        done});
    return true;
}

std::function<void()> OperationRunner::run(const Record& operation) {
    const auto follower = deps_.follower(operation.id);
    const auto ended = [&follower](const Outcome& outcome) -> std::function<void()> {
        return [follower, outcome] {
            if (follower) follower->end(outcome);
        };
    };
    try {
        const Outcome outcome = outcome_of(operation, follower.get());
        if (outcome.restarting) {
            // This process ends soon; the next one goes on with the queue.
            deps_.log(30, "operation handed off to self restart", Json{{"id", operation.id}});
            std::lock_guard lock(mutex_);
            handed_over_ = true;
            return [] {};
        }
        deps_.store->finish(operation.id, outcome.error, deps_.now_ms());
        deps_.log(30, "operation finished", Json{{"id", operation.id}, {"ok", !outcome.error}, {"error", fields::or_null(outcome.error)}});
        return ended(outcome);
    } catch (const std::exception& error) {
        deps_.log(50, "operation runner failed", Json{{"id", operation.id}, {"err", error.what()}});
        return ended(Outcome::failed("unexpected"));
    }
}

Outcome OperationRunner::outcome_of(const Record& operation, Follower* follower) {
    const std::string& id = operation.id;
    try {
        Job job{operation, "local", std::nullopt, &stopping_, {}};
        if (follower != nullptr) job.progress = follower;
        job.record = [this, &id, &progress = *job.progress](const StepResult& step) {
            deps_.store->append_step(id, step);
            progress.step(step);
        };
        if (operation.requester_peer_id) {
            job.actor = "federation:" + operation.requested_by;
            job.requester = deps_.find_peer(*operation.requester_peer_id);
            job.progress->enter("authorize");
            const Denial denied = deps_.permits->consume(id, [&] { return deps_.reauthorize(operation); }, deps_.now_ms());
            if (denied) {
                job.record({"authorize", false, *denied});
                return Outcome::failed("remote_operation_unauthorized: " + *denied);
            }
        }
        return deps_.execute(job);
    } catch (const std::exception& error) {
        return Outcome::failed("unexpected: " + std::string(error.what()));
    }
}

void OperationRunner::settle_restarts(const std::optional<std::string>& boot_hash) {
    for (auto& operation : deps_.store->with_status("restarting")) {
        const auto expected = fields::text(operation.meta, "expected_hash");
        const auto follower = deps_.resumed(operation, stopping_);
        update::Progress& progress = follower ? *follower : update::Progress::none();
        std::optional<std::string> error;
        if (!expected || expected->empty() || expected != boot_hash) {
            error = "再起動後の版 " + boot_hash.value_or("unknown") + " が期待した " + expected.value_or("unknown") + " と違う";
            progress.step({"version", false, *error});
        } else {
            try {
                deps_.recover_self(operation, *expected, stopping_, progress);
            } catch (const std::exception& failure) {
                error = failure.what();
            }
        }
        // This process ends in the middle, perhaps because of this very restart: the next one goes on from what was written down.
        if (error && stopping_) return;
        deps_.store->append_step(operation.id, {"restart", !error, error ? *error : "Excubitor サービス本体を " + *expected + " で更新しました"});
        const auto failed = error ? std::optional("restart: " + *error) : std::nullopt;
        deps_.store->finish(operation.id, failed, deps_.now_ms());
        if (follower) follower->end({false, failed});
    }
}

} // namespace excubitor::operations
