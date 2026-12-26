// Domain: federation
#include "operations/runner.hpp"

#include "common/json_fields.hpp"
#include "daily/daily_store.hpp"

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
}

void OperationRunner::start(const std::optional<std::string>& boot_hash) {
    for (const auto& operation : deps_.store->with_status("running")) {
        deps_.store->append_step(operation.id, {"interrupted", false, "実行中に Excubitor が止まった"});
        deps_.store->finish(operation.id, "interrupted: 実行中に Excubitor が止まった", deps_.now_ms());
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
    changed_.wait(lock, [this] { return ended_ || (!busy_ && !woken_); });
}

bool OperationRunner::stop(std::chrono::milliseconds grace) {
    stopping_ = true;
    deps_.permits->clear();
    std::unique_lock lock(mutex_);
    changed_.notify_all();
    if (!thread_.joinable()) return true;
    return changed_.wait_for(lock, grace, [this] { return ended_; });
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
        guarded("operation runner failed", [this] { drain(); });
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

std::optional<Outcome> OperationRunner::run_one(const Record& operation) {
    const std::string& id = operation.id;
    const auto daily = [this](const auto& work) { return deps_.database->with([&](db::Database& db) { return work(daily::DailyStore(db)); }); };
    if (!daily([&](daily::DailyStore store) { return store.begin_manual_update(id); })) return std::nullopt;
    struct Slot {
        std::function<void()> release;
        ~Slot() {
            try {
                release();
            } catch (const std::exception&) {
                // The supervisor clears a slot left behind at its next boot.
            }
        }
    } slot{[&] {
        // Gone too when the request was not allowed to run.
        (void)deps_.site_tokens->take(id);
        daily([&](daily::DailyStore store) { store.end_manual_update(id); return true; });
    }};
    try {
        deps_.store->mark_running(id, deps_.now_ms());
        Job job{operation, "local", std::nullopt, &stopping_, [this, &id](const StepResult& step) { deps_.store->append_step(id, step); }};
        if (operation.requester_peer_id) {
            job.actor = "federation:" + operation.requested_by;
            job.requester = deps_.find_peer(*operation.requester_peer_id);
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

void OperationRunner::drain() {
    while (!stopping_) {
        const auto queued = deps_.store->with_status("queued");
        if (queued.empty()) return;
        const Record& next = queued.front();
        deps_.log(30, "operation started",
                  Json{{"id", next.id}, {"target", next.target.json()}, {"action", next.action}, {"by", next.requested_by}});
        const auto outcome = run_one(next);
        if (!outcome) {
            // It stays first in the queue.
            deps_.log(30, "operation deferred while daily update is active", Json{{"id", next.id}, {"retry_ms", deps_.daily_retry.count()}});
            std::lock_guard lock(mutex_);
            retry_at_ = std::chrono::steady_clock::now() + deps_.daily_retry;
            return;
        }
        if (outcome->restarting) {
            // This process ends soon; the next one goes on with the queue.
            deps_.log(30, "operation handed off to self restart", Json{{"id", next.id}});
            return;
        }
        deps_.store->finish(next.id, outcome->error, deps_.now_ms());
        deps_.log(30, "operation finished", Json{{"id", next.id}, {"ok", !outcome->error}, {"error", fields::or_null(outcome->error)}});
    }
}

void OperationRunner::settle_restarts(const std::optional<std::string>& boot_hash) {
    for (auto& operation : deps_.store->with_status("restarting")) {
        const auto expected = fields::text(operation.meta, "expected_hash");
        std::optional<std::string> error;
        if (!expected || expected->empty() || expected != boot_hash) {
            error = "再起動後の版 " + boot_hash.value_or("unknown") + " が期待した " + expected.value_or("unknown") + " と違う";
        } else {
            try {
                deps_.recover_self(operation, *expected, stopping_);
            } catch (const std::exception& failure) {
                error = failure.what();
            }
        }
        deps_.store->append_step(operation.id, {"restart", !error, error ? *error : "Excubitor サービス本体を " + *expected + " で更新しました"});
        deps_.store->finish(operation.id, error ? std::optional("restart: " + *error) : std::nullopt, deps_.now_ms());
    }
}

} // namespace excubitor::operations
