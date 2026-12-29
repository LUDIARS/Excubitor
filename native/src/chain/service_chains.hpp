// Domain: service-chain
// @spec サービスの作業チェーン / 受け付けてから答えるまで
// The chains other services and the screens asked this service for. portus::ChainHost decides what to answer and when; this
// class gives it a lock, a clock, the ledger and one thread of its own:
//   - what a `durable` chain says is saved first, and only then answered, pushed or started
//   - nothing is read back, saved or answered unless this process owns the ledger (LedgerLock)
//   - answers, pushes, starts and stops leave from that thread, in the order they came up
// The connection (Celeritas, HTTPS, WebSocket) stays outside: it calls accept(), read() and cancel(), and gets `send`.
#pragma once

#include "chain/ledger.hpp"
#include "chain/ledger_lock.hpp"

#include <lapilli/json.hpp>
#include <portus/chain_host.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace excubitor::chain {

struct ServiceChainsDeps {
    ChainLedger* ledger = nullptr;
    /** Taken before the ledger is read back, given back by stop(). */
    LedgerLock* lock = nullptr;
    /** One answer, push or refusal for a connection. With `end_stream` nothing more comes for its request. */
    std::function<void(const portus::ChainOutgoing&)> send;
    /** The pushes go to a later request, which is answered after this call: nothing of this one may be started any more. */
    std::function<void(const portus::ChainDestination&)> release;
    /** The work of this chain, which was under way when the process ended, is gone on with now: whoever does it tells change() as before. */
    std::function<bool(const portus::ChainRecord&)> goes_on = [](const portus::ChainRecord&) { return false; };
    /** These units are to stop. The work then calls confirm_cancelled, or finish when it was done first. */
    std::function<void(const portus::ChainKey&, const std::vector<std::string>& units)> stop_units;
    /** Milliseconds since the UNIX epoch. */
    std::function<std::int64_t()> now_ms;
    std::function<void(int level, const std::string& message, const lapilli::Json& fields)> log;
    portus::ChainHostOptions options;
    /** The wait before the ledger is tried again. */
    std::chrono::milliseconds save_retry{1'000};
    /** The wait before the lock is asked for again. */
    std::chrono::milliseconds lock_retry{3'000};
};

/** Thread-safety: thread-safe, except start() and stop(), which are the owner's. Reentrancy: ServiceChainsDeps, `run` and `reply` are called without the lock held and may call back, but never stop(); the work given to change() runs with the lock held and must not. */
class ServiceChains {
public:
    /** Starts the work of a chain that was taken. It must come back soon: the work itself runs elsewhere and tells what it did through change(). */
    using Run = std::function<void(const portus::ChainKey&)>;
    using Reply = std::function<void(const portus::CancelChainReply&)>;

    ServiceChains(ServiceChainsDeps deps, std::vector<portus::ChainOperation> operations);
    ~ServiceChains();
    ServiceChains(const ServiceChains&) = delete;
    ServiceChains& operator=(const ServiceChains&) = delete;

    /** Once, before the first request: what was under way when the service stopped ends as `interrupted`, unless `goes_on`. While another process owns the ledger every chain is refused as `unavailable`, and the thread goes on asking for the lock. Throws SqliteError. */
    void start();
    /** What is still to be saved and sent goes out once, then the lock is given back; a chain under way stays in the ledger until the next start. */
    void stop();

    /** The peer, its rights and `params` were checked. `run` is called for a new chain, once it is saved; never for one that ended before that. */
    [[nodiscard]] portus::ChainAdmission accept(const portus::ChainPeer& peer, std::uint16_t operation, std::uint16_t contract_version, const portus::ChainContext& context,
                                                std::string digest, const portus::ChainDestination& from, Run run);
    [[nodiscard]] std::optional<portus::ChainError> read(const portus::ChainPeer& peer, const portus::ReadChainRequest& request, const portus::ChainDestination& from);
    /** `reply` once the cancel is saved; the error at once. */
    [[nodiscard]] std::optional<portus::ChainError> cancel(const portus::ChainPeer& peer, const portus::CancelChainRequest& request, Reply reply);

    /** The work went on. False: the chain is not kept any more. */
    bool change(const portus::ChainKey& key, const std::function<void(portus::ChainTree&, std::int64_t now_ms)>& work);
    /** The chain is kept, or no one can tell now (its row cannot be read, the ledger is not ours): accept() then has the answer. */
    [[nodiscard]] bool known(const portus::ChainKey& key);
    /** Chains can be asked for now: the ledger is ours, and stop() did not come. */
    [[nodiscard]] bool available() const {
        std::lock_guard lock(mutex_);
        return !closed();
    }
    /** The `ctx` for a unit that calls another service. */
    [[nodiscard]] std::optional<portus::ChainContext> child_context(const portus::ChainKey& key, const std::string& unit) const;

    void set_writable(std::uint64_t connection, bool writable);
    void drop_connection(std::uint64_t connection);
    void revoke_subject(const std::string& subject);
    void revoke_all_subjects();

private:
    /** What waits for a chain's next save. */
    using Waiting = std::vector<std::function<void()>>;
    using Clock = std::chrono::steady_clock;

    /** Takes the lock and reads the ledger back. False: another process has it. Throws SqliteError; the lock is then kept for the next try. */
    bool open();
    /** No chain can be asked for now. The lock is held. */
    [[nodiscard]] bool closed() const { return stopping_ || !open_ || lost_; }
    /** The ledger is still ours. When not, what was to be saved or sent is dropped: its next owner has the say. The lock is held. */
    bool ours();
    [[nodiscard]] const portus::ChainOperation* declared(std::uint16_t operation, std::uint16_t contract_version) const;
    [[nodiscard]] std::int64_t now() const { return deps_.now_ms(); }
    /** Turns what the host said into work for the thread. The lock is held. */
    void take(portus::ChainHostOutput&& out);
    void after_save(const portus::ChainKey& key, bool durable, std::function<void()> work);
    void loop();
    /** Saves one chain and gives the lock back meanwhile. False: the ledger refused. */
    bool save_one(const portus::ChainKey& key, std::unique_lock<std::mutex>& lock);
    bool save_all(std::unique_lock<std::mutex>& lock);
    void send_all(std::unique_lock<std::mutex>& lock);
    void warn(const std::string& message, const portus::ChainKey& key, const std::string& reason) const;

    ServiceChainsDeps deps_;
    const std::vector<portus::ChainOperation> operations_;
    mutable std::mutex mutex_;
    std::condition_variable changed_;
    portus::ChainHost host_;
    /** Rows the ledger could not read: refused until they are too old. */
    std::set<portus::ChainKey> unreadable_;
    std::deque<std::function<void()>> outbox_;
    std::set<portus::ChainKey> unsaved_;
    std::map<portus::ChainKey, Waiting> waiting_;
    std::optional<Clock::time_point> retry_at_;
    /** The last save failed; only the first failure is logged. Only the thread uses it. */
    bool retrying_ = false;
    /** Something changed since the thread last looked. */
    bool woken_ = false;
    /** The ledger is ours and was read back. */
    bool open_ = false;
    /** It was ours and is not any more: over until the next start of the process. */
    bool lost_ = false;
    bool stopping_ = false;
    std::thread thread_;
};

} // namespace excubitor::chain
