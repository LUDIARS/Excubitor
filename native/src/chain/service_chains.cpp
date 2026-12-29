// Domain: service-chain
#include "chain/service_chains.hpp"

#include <algorithm>
#include <exception>
#include <iterator>
#include <utility>

namespace excubitor::chain {
namespace {

constexpr int kInfo = 30;
constexpr int kWarn = 40;
constexpr int kError = 50;

/** The longest sleep: a clock that was set back or forth is noticed within this. */
constexpr std::int64_t kLongestSleepMs = 60'000;

} // namespace

ServiceChains::ServiceChains(ServiceChainsDeps deps, std::vector<portus::ChainOperation> operations)
    : deps_(std::move(deps)), operations_(std::move(operations)), host_(deps_.options) {}

ServiceChains::~ServiceChains() { stop(); }

void ServiceChains::start() {
    if (!open()) deps_.log(kWarn, "chain: the lock of the ledger was not given; chains are refused until it is", {{"reason", deps_.lock->problem()}});
    thread_ = std::thread([this] { loop(); });
}

bool ServiceChains::open() {
    if (!deps_.lock->take()) return false;
    const auto loaded = deps_.ledger->load(now());
    // Asked without the lock: it may look into the database.
    std::set<portus::ChainKey> going_on;
    for (const auto& record : loaded.records) {
        if (record.envelope.state == portus::ChainState::pending && deps_.goes_on(record)) going_on.insert(record.key);
    }
    std::unique_lock lock(mutex_);
    unreadable_.insert(loaded.unreadable.begin(), loaded.unreadable.end());
    for (const auto& record : loaded.records) {
        const auto* operation = declared(record.operation, record.contract_version);
        portus::ChainHostOutput out;
        if (!operation || !host_.restore(record, *operation, now(), out, going_on.contains(record.key) ? portus::ChainRestore::resume : portus::ChainRestore::interrupt)) {
            // Nothing can ask for it any more, or it may have been done.
            if (record.deadline_ms + portus::kChainIdentityMs <= now()) out.forget.push_back(record.key);
            else unreadable_.insert(record.key);
        }
        take(std::move(out));
    }
    const auto unreadable = unreadable_;
    // So that the first to ask already reads `interrupted`; what cannot be saved now is tried again by the thread.
    (void)save_all(lock);
    open_ = true;
    lock.unlock();
    for (const auto& key : unreadable) warn("chain: a saved chain cannot be read; the same request is refused", key, "unreadable");
    return true;
}

void ServiceChains::stop() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
    }
    changed_.notify_all();
    if (thread_.joinable()) thread_.join();
    // Only now: the next owner reads back what the thread saved last.
    deps_.lock->release();
}

portus::ChainAdmission ServiceChains::accept(const portus::ChainPeer& peer, std::uint16_t operation, std::uint16_t contract_version, const portus::ChainContext& context,
                                             std::string digest, const portus::ChainDestination& from, Run run) {
    const auto refused = [](portus::ChainError error) { return portus::ChainAdmission{portus::ChainAdmission::Kind::refused, error}; };
    const auto* wanted = declared(operation, contract_version);
    if (!wanted) return refused(portus::ChainError::version_unsupported);
    const portus::ChainKey key{peer.service, context.chain, context.call};
    std::lock_guard lock(mutex_);
    if (closed() || unreadable_.contains(key)) return refused(portus::ChainError::unavailable);
    portus::ChainHostOutput out;
    const auto admission = host_.accept(peer, *wanted, context, std::move(digest), from, now(), out);
    if (admission.kind == portus::ChainAdmission::Kind::started) {
        after_save(key, wanted->durable, [this, key, run = std::move(run)] {
            bool open = false;
            (void)change(key, [&](portus::ChainTree& tree, std::int64_t) { open = !tree.finished(); });
            if (open) run(key);
        });
    }
    take(std::move(out));
    return admission;
}

std::optional<portus::ChainError> ServiceChains::read(const portus::ChainPeer& peer, const portus::ReadChainRequest& request, const portus::ChainDestination& from) {
    std::lock_guard lock(mutex_);
    if (closed() || unreadable_.contains({peer.service, request.chain, request.call})) return portus::ChainError::unavailable;
    portus::ChainHostOutput out;
    const auto error = host_.read(peer, request, from, now(), out);
    take(std::move(out));
    return error;
}

std::optional<portus::ChainError> ServiceChains::cancel(const portus::ChainPeer& peer, const portus::CancelChainRequest& request, Reply reply) {
    const portus::ChainKey key{peer.service, request.chain, request.call};
    std::lock_guard lock(mutex_);
    if (closed() || unreadable_.contains(key)) return portus::ChainError::unavailable;
    portus::ChainHostOutput out;
    const auto result = host_.cancel(peer, request, now(), out);
    if (result.error) return result.error;
    // A repeated cancel waits as well while the first one is not saved.
    const bool saving = std::ranges::find(out.save, key) != out.save.end() || unsaved_.contains(key);
    after_save(key, saving, [reply = std::move(reply), answer = result.reply] { reply(answer); });
    take(std::move(out));
    return std::nullopt;
}

bool ServiceChains::change(const portus::ChainKey& key, const std::function<void(portus::ChainTree&, std::int64_t now_ms)>& work) {
    std::lock_guard lock(mutex_);
    auto* tree = lost_ ? nullptr : host_.tree(key);
    if (!tree) return false;
    const auto at = now();
    work(*tree, at);
    portus::ChainHostOutput out;
    host_.flush(key, at, out);
    take(std::move(out));
    return true;
}

bool ServiceChains::known(const portus::ChainKey& key) {
    std::lock_guard lock(mutex_);
    return closed() || unreadable_.contains(key) || host_.tree(key) != nullptr;
}

std::optional<portus::ChainContext> ServiceChains::child_context(const portus::ChainKey& key, const std::string& unit) const {
    std::lock_guard lock(mutex_);
    return host_.child_context(key, unit, now());
}

void ServiceChains::set_writable(std::uint64_t connection, bool writable) {
    std::lock_guard lock(mutex_);
    portus::ChainHostOutput out;
    host_.set_writable(connection, writable, now(), out);
    take(std::move(out));
}

void ServiceChains::drop_connection(std::uint64_t connection) {
    std::lock_guard lock(mutex_);
    host_.drop_connection(connection);
}

void ServiceChains::revoke_subject(const std::string& subject) {
    std::lock_guard lock(mutex_);
    portus::ChainHostOutput out;
    host_.revoke_subject(subject, now(), out);
    take(std::move(out));
}

void ServiceChains::revoke_all_subjects() {
    std::lock_guard lock(mutex_);
    portus::ChainHostOutput out;
    host_.revoke_all_subjects(now(), out);
    take(std::move(out));
}

const portus::ChainOperation* ServiceChains::declared(std::uint16_t operation, std::uint16_t contract_version) const {
    const auto found = std::ranges::find_if(operations_, [&](const portus::ChainOperation& each) {
        return each.operation == operation && each.contract_version == contract_version;
    });
    return found == operations_.end() ? nullptr : &*found;
}

void ServiceChains::after_save(const portus::ChainKey& key, bool durable, std::function<void()> work) {
    if (durable) waiting_[key].push_back(std::move(work));
    else outbox_.push_back(std::move(work));
}

bool ServiceChains::ours() {
    if (lost_ || deps_.lock->held()) return !lost_;
    lost_ = true;
    outbox_.clear();
    unsaved_.clear();
    waiting_.clear();
    return false;
}

void ServiceChains::take(portus::ChainHostOutput&& out) {
    if (lost_) return;
    for (const auto& key : out.check) {
        auto* tree = host_.tree(key);
        auto units = tree ? tree->take_stops() : std::vector<std::string>{};
        if (!units.empty()) outbox_.push_back([this, key, units = std::move(units)] { deps_.stop_units(key, units); });
    }
    for (const auto& to : out.released) {
        const auto last = std::ranges::find(out.frames.rbegin(), out.frames.rend(), to, &portus::ChainOutgoing::to);
        // Its pushes go to another request from now on, and that one is answered only after this one was let go.
        if (last == out.frames.rend()) outbox_.push_back([this, to] { deps_.release(to); });
        else last->end_stream = true;
    }
    for (auto& frame : out.frames) outbox_.push_back([this, frame = std::move(frame)] { deps_.send(frame); });
    for (const auto& key : out.save) unsaved_.insert(key);
    for (const auto& key : out.forget) {
        outbox_.push_back([this, key] { deps_.ledger->forget(key); });
        // What waited for a save of this chain has nothing to wait for.
        unsaved_.erase(key);
        waiting_.erase(key);
    }
    woken_ = true;
    changed_.notify_all();
}

bool ServiceChains::save_one(const portus::ChainKey& key, std::unique_lock<std::mutex>& lock) {
    if (!ours()) return false;
    const auto record = host_.record(key);
    unsaved_.erase(key);
    Waiting after;
    if (const auto found = waiting_.find(key); found != waiting_.end()) {
        after = std::move(found->second);
        waiting_.erase(found);
    }
    // Kept no longer: a reply may still go, and a start sees that the chain is gone.
    bool saved = !record;
    if (record) {
        lock.unlock();
        try {
            deps_.ledger->save(*record, now());
            saved = true;
        } catch (const std::exception& error) {
            if (!retrying_) warn("chain: a chain could not be saved; its answer waits", key, error.what());
        }
        lock.lock();
    }
    retrying_ = !saved;
    if (!saved) {
        unsaved_.insert(key);
        auto& later = waiting_[key];
        later.insert(later.begin(), std::make_move_iterator(after.begin()), std::make_move_iterator(after.end()));
        return false;
    }
    for (auto& work : after) outbox_.push_back(std::move(work));
    if (!record) return true;
    portus::ChainHostOutput out;
    host_.saved(key, record->envelope.seq, now(), out);
    take(std::move(out));
    return true;
}

bool ServiceChains::save_all(std::unique_lock<std::mutex>& lock) {
    // The ones that are due now: what a save brings up again waits for the next round.
    const std::vector<portus::ChainKey> due(unsaved_.begin(), unsaved_.end());
    return std::ranges::all_of(due, [&](const portus::ChainKey& key) { return save_one(key, lock); });
}

void ServiceChains::send_all(std::unique_lock<std::mutex>& lock) {
    while (!outbox_.empty() && ours()) {
        const auto work = std::move(outbox_.front());
        outbox_.pop_front();
        lock.unlock();
        try {
            work();
        } catch (const std::exception& error) {
            deps_.log(kWarn, "chain: an answer or a start failed", {{"reason", error.what()}});
        }
        lock.lock();
    }
}

void ServiceChains::loop() {
    std::unique_lock lock(mutex_);
    while (!open_) {
        if (changed_.wait_for(lock, deps_.lock_retry, [this] { return stopping_; })) return;
        lock.unlock();
        try {
            if (open()) deps_.log(kInfo, "chain: the lock of the ledger was given and the chains were read back", lapilli::Json::object());
        } catch (const std::exception& error) {
            deps_.log(kWarn, "chain: the ledger could not be read back; it is tried again", {{"reason", error.what()}});
        }
        lock.lock();
    }
    while (!lost_) {
        portus::ChainHostOutput out;
        host_.poll(now(), out);
        take(std::move(out));
        send_all(lock);
        if (!unsaved_.empty() && (stopping_ || !retry_at_ || Clock::now() >= *retry_at_)) {
            retry_at_.reset();
            if (save_all(lock)) continue;
            retry_at_ = Clock::now() + deps_.save_retry;
        }
        if (!outbox_.empty() || lost_) continue;
        if (stopping_) return;
        // The lock was held since the last look, so this sees every change; later ones wake.
        woken_ = false;
        const auto due = host_.next_due();
        auto until = Clock::now() + std::chrono::milliseconds(due ? std::clamp(*due - now(), std::int64_t{0}, kLongestSleepMs) : kLongestSleepMs);
        if (retry_at_) until = (std::min)(until, *retry_at_);
        changed_.wait_until(lock, until, [this] { return stopping_ || woken_; });
    }
    lock.unlock();
    deps_.log(kError, "chain: the lock of the ledger is gone; chains are refused until the next start", lapilli::Json::object());
}

void ServiceChains::warn(const std::string& message, const portus::ChainKey& key, const std::string& reason) const {
    deps_.log(kWarn, message, {{"service", key.service}, {"chain", key.chain}, {"call", key.call}, {"reason", reason}});
}

} // namespace excubitor::chain
