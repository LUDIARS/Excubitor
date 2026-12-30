// Domain: service-chain
// The chains this service is asked for: saved before they are answered or started, the same request done once, also
// after a restart, and the identity kept for 24 hours.
#include "lapilli/test/check.hpp"

#include "chain/service_chains.hpp"
#include "support/test_support.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>
#include <portus/chain_message.hpp>
#include <portus/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace chain = excubitor::chain;
namespace db = excubitor::db;
namespace test = excubitor::test;
using portus::ChainAdmission;
using portus::ChainError;
using portus::ChainKey;
using portus::ChainState;
using portus::UnitEffect;
using portus::UnitStatus;

namespace {

constexpr std::int64_t kStart = 1'800'000'000'000;
constexpr std::uint16_t kOperation = 0x7001;
const portus::ChainPeer kPeer{"concordia", ""};
const ChainKey kKey{"concordia", "c-1", "1"};
const std::string kDigest(64, 'a');
const std::string kOther(64, 'b');

portus::ChainOperation operation(bool durable = true) {
    portus::ChainOperation out;
    out.operation = kOperation;
    out.root_name = "service-start";
    out.timeout_ms = 600'000;
    out.cancellable = true;
    out.durable = durable;
    return out;
}

portus::ChainContext context(const std::string& id = "c-1") {
    portus::ChainContext out;
    out.chain = id;
    return out;
}

portus::ChainDestination to(std::uint32_t request_id) {
    portus::ChainDestination out;
    out.connection = 1;
    out.request_id = request_id;
    out.encoding = portus::ChainEncoding::json;
    return out;
}

/** One start of the service on a database that stays. */
class Service {
public:
    explicit Service(db::SharedDatabase& database, std::vector<portus::ChainOperation> operations = {operation()}, const std::string& lock = ":memory:")
        : database_(database), ledger_(database), lock_(lock) {
        chain::ServiceChainsDeps deps;
        deps.ledger = &ledger_;
        deps.lock = &lock_;
        deps.send = [this](const portus::ChainOutgoing& frame) {
            note([&] {
                sent.push_back(frame);
                released_when_sent.push_back(released);
                if (frame.kind != portus::ServiceFrameKind::error) saved_when_sent.push_back(saved_seq());
            });
        };
        deps.release = [this](const portus::ChainDestination& at) { note([&] { released.push_back(at.request_id); }); };
        deps.stop_units = [this](const ChainKey&, const std::vector<std::string>& units) { note([&] { stopped.insert(stopped.end(), units.begin(), units.end()); }); };
        deps.now_ms = [this] { return now.load(); };
        deps.log = [this](int, const std::string& message, const lapilli::Json&) { note([&] { logged.push_back(message); }); };
        deps.save_retry = std::chrono::milliseconds(20);
        deps.lock_retry = std::chrono::milliseconds(20);
        chains = std::make_unique<chain::ServiceChains>(std::move(deps), std::move(operations));
    }
    ~Service() { chains->stop(); }
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;

    ChainAdmission ask(std::uint32_t request_id, const std::string& digest = kDigest, const std::string& id = "c-1") {
        return chains->accept(kPeer, kOperation, 1, context(id), digest, to(request_id), [this](const ChainKey& key) { note([&] { started.push_back(key.chain); }); });
    }
    bool begin(const ChainKey& key = kKey) {
        return chains->change(key, [](portus::ChainTree& tree, std::int64_t at) { (void)tree.start("1", at); });
    }
    bool finish(const ChainKey& key = kKey) {
        return chains->change(key, [](portus::ChainTree& tree, std::int64_t at) {
            (void)tree.set_data(portus::Json::object({{"outcome", "started"}}), at);
            (void)tree.finish("1", at, UnitEffect::committed);
        });
    }
    /** Waits until `done`, looked at with the notes held. */
    bool until(const std::function<bool()>& done) {
        std::unique_lock lock(mutex_);
        return changed_.wait_for(lock, std::chrono::seconds(10), done);
    }
    portus::ChainEnvelope envelope(std::size_t index) {
        std::lock_guard lock(mutex_);
        return *portus::parse_chain_envelope(portus::Json::parse(sent.at(index).body)).value;
    }
    /** The last number the ledger holds for the chain; 0: no row. */
    std::uint64_t saved_seq() {
        const auto rows = ledger_.load(now.load()).records;
        return rows.empty() ? 0 : rows.front().envelope.seq;
    }
    std::size_t rows() {
        return database_.with([](db::Database& db) { return db.all("SELECT chain FROM process_chains").size(); });
    }

    std::atomic<std::int64_t> now{kStart};
    std::vector<portus::ChainOutgoing> sent;
    std::vector<std::uint64_t> saved_when_sent;
    std::vector<std::uint32_t> released;
    /** What was let go before each frame. */
    std::vector<std::vector<std::uint32_t>> released_when_sent;
    std::vector<std::string> started;
    std::vector<std::string> stopped;
    std::vector<std::string> logged;
    std::vector<portus::CancelChainReply> replies;
    std::unique_ptr<chain::ServiceChains> chains;

    void note(const std::function<void()>& write) {
        {
            std::lock_guard lock(mutex_);
            write();
        }
        changed_.notify_all();
    }

private:
    db::SharedDatabase& database_;
    chain::ChainLedger ledger_;
    chain::LedgerLock lock_;
    std::mutex mutex_;
    std::condition_variable changed_;
};

/** Asks again until `done`: for what the service tells no one. */
bool soon(const std::function<bool()>& done) {
    for (int turn = 0; turn < 1'000; ++turn) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

/** Refuses every write to the table until it goes. */
class Broken {
public:
    explicit Broken(db::SharedDatabase& database) : database_(database) {
        database_.with([](db::Database& db) { db.exec("CREATE TRIGGER broken BEFORE INSERT ON process_chains BEGIN SELECT RAISE(ABORT, 'no room'); END"); });
    }
    ~Broken() {
        database_.with([](db::Database& db) { db.exec("DROP TRIGGER broken"); });
    }
    Broken(const Broken&) = delete;
    Broken& operator=(const Broken&) = delete;

private:
    db::SharedDatabase& database_;
};

} // namespace

LAPILLI_TEST("chain: saved before it starts and before every answer; the same request is done once") {
    db::SharedDatabase database(":memory:", true);
    Service service(database);
    service.chains->start();
    LAPILLI_CHECK(service.ask(7).kind == ChainAdmission::Kind::started);
    LAPILLI_CHECK(service.until([&] { return service.started.size() == 1; }));
    LAPILLI_CHECK(service.begin());
    LAPILLI_CHECK(service.finish());
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 1; }));
    LAPILLI_CHECK(service.sent.at(0).end_stream && service.released.empty());
    const auto answer = service.envelope(0);
    LAPILLI_CHECK(answer.state == ChainState::succeeded);
    LAPILLI_CHECK(service.saved_when_sent.at(0) >= answer.seq);

    // Again: answered from what is kept. Another request under the same name is refused.
    LAPILLI_CHECK(service.ask(8).kind == ChainAdmission::Kind::existing);
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 2; }));
    LAPILLI_CHECK(service.envelope(1) == answer);
    const auto other = service.ask(9, kOther);
    LAPILLI_CHECK(other.kind == ChainAdmission::Kind::refused && other.error == ChainError::conflict);
    LAPILLI_CHECK_EQ(service.started.size(), std::size_t{1});
}

LAPILLI_TEST("chain: pending after the wait, then a push with a saved number") {
    db::SharedDatabase database(":memory:", true);
    Service service(database);
    service.chains->start();
    (void)service.ask(7);
    LAPILLI_CHECK(service.until([&] { return service.started.size() == 1; }));
    LAPILLI_CHECK(service.begin());
    service.now += 1'000;
    // The clock of the test does not wake the thread; any call does.
    service.chains->set_writable(1, true);
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 1; }));
    LAPILLI_CHECK(service.envelope(0).state == ChainState::pending);
    LAPILLI_CHECK(service.finish());
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 2; }));
    LAPILLI_CHECK(service.sent.at(1).kind == portus::ServiceFrameKind::push);
    LAPILLI_CHECK(service.envelope(1).state == ChainState::succeeded);
    LAPILLI_CHECK(service.saved_when_sent.at(1) >= service.envelope(1).seq);
}

LAPILLI_TEST("chain: a later request takes the pushes over, and is answered after the one before was let go") {
    db::SharedDatabase database(":memory:", true);
    Service service(database);
    service.chains->start();
    (void)service.ask(7);
    LAPILLI_CHECK(service.until([&] { return service.started.size() == 1; }));
    LAPILLI_CHECK(service.begin());
    service.now += 1'000;
    service.chains->set_writable(1, true);
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 1; }));
    LAPILLI_CHECK(!service.sent.at(0).end_stream && service.released.empty());

    LAPILLI_CHECK(!service.chains->read(kPeer, {"c-1", "1", 0}, to(8)));
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 2; }));
    LAPILLI_CHECK(service.sent.at(1).to == to(8) && !service.sent.at(1).end_stream);
    LAPILLI_CHECK(service.released_when_sent.at(1) == std::vector<std::uint32_t>{7});
    LAPILLI_CHECK(service.finish());
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 3; }));
    LAPILLI_CHECK(service.sent.at(2).to == to(8) && service.sent.at(2).end_stream);
    LAPILLI_CHECK_EQ(service.released.size(), std::size_t{1});
}

LAPILLI_TEST("chain: a restart keeps what ended, ends what was under way, and never goes back in number") {
    db::SharedDatabase database(":memory:", true);
    std::uint64_t told = 0;
    {
        Service service(database);
        service.chains->start();
        (void)service.ask(1, kDigest, "c-done");
        LAPILLI_CHECK(service.until([&] { return service.started.size() == 1; }));
        LAPILLI_CHECK(service.begin({"concordia", "c-done", "1"}));
        LAPILLI_CHECK(service.finish({"concordia", "c-done", "1"}));
        LAPILLI_CHECK(service.until([&] { return service.sent.size() == 1; }));
        (void)service.ask(2);
        LAPILLI_CHECK(service.until([&] { return service.started.size() == 2; }));
        LAPILLI_CHECK(service.begin());
        service.now += 1'000;
        service.chains->set_writable(1, true);
        LAPILLI_CHECK(service.until([&] { return service.sent.size() == 2; }));
        told = service.envelope(1).seq;
    }
    Service service(database);
    service.chains->start();
    LAPILLI_CHECK(service.ask(3).kind == ChainAdmission::Kind::existing);
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 1; }));
    const auto interrupted = service.envelope(0);
    LAPILLI_CHECK(interrupted.state == ChainState::failed);
    LAPILLI_CHECK_EQ(interrupted.trace.back().error.value_or(portus::ChainProblem{}).kind, std::string("interrupted"));
    LAPILLI_CHECK(interrupted.seq > told);
    LAPILLI_CHECK(service.saved_when_sent.at(0) > 0);
    LAPILLI_CHECK(!service.chains->read(kPeer, {"c-done", "1", 0}, to(4)));
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 2; }));
    LAPILLI_CHECK(service.envelope(1).state == ChainState::succeeded);
    LAPILLI_CHECK(service.started.empty());
}

LAPILLI_TEST("chain: after its hour the result is gone, after 24 hours more the identity too") {
    db::SharedDatabase database(":memory:", true);
    Service service(database);
    service.chains->start();
    (void)service.ask(1);
    LAPILLI_CHECK(service.until([&] { return service.started.size() == 1; }));
    (void)service.begin();
    (void)service.finish();
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 1; }));
    const auto gone = [&](std::int64_t at) {
        service.now = at;
        service.chains->set_writable(1, true);
        return soon([&] { return !service.chains->change(kKey, [](portus::ChainTree&, std::int64_t) {}); });
    };
    LAPILLI_CHECK(gone(kStart + portus::kChainDefaultRetainMs));
    const auto late = service.ask(2);
    LAPILLI_CHECK(late.kind == ChainAdmission::Kind::refused && late.error == ChainError::gone);
    LAPILLI_CHECK_EQ(service.rows(), std::size_t{1});
    service.now = kStart + portus::kChainIdentityMs + portus::kChainDefaultRetainMs;
    service.chains->set_writable(1, true);
    LAPILLI_CHECK(soon([&] { return service.rows() == 0; }));
    LAPILLI_CHECK(service.ask(3).kind == ChainAdmission::Kind::started);
}

LAPILLI_TEST("chain: while the ledger refuses, nothing starts and nothing is told; it goes on by itself") {
    db::SharedDatabase database(":memory:", true);
    Service service(database);
    service.chains->start();
    {
        const Broken broken(database);
        (void)service.ask(1);
        LAPILLI_CHECK(service.until([&] { return service.logged.size() == 1; }));
        service.now += 5'000;
        service.chains->set_writable(1, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        LAPILLI_CHECK(service.until([&] { return service.started.empty() && service.sent.empty() && service.logged.size() == 1; }));
    }
    LAPILLI_CHECK(service.until([&] { return service.started.size() == 1 && service.sent.size() == 1; }));
    LAPILLI_CHECK(service.envelope(0).state == ChainState::pending);
}

LAPILLI_TEST("chain: a cancel stops the units under way and is answered once it is saved") {
    db::SharedDatabase database(":memory:", true);
    Service service(database);
    service.chains->start();
    (void)service.ask(1);
    LAPILLI_CHECK(service.until([&] { return service.started.size() == 1; }));
    LAPILLI_CHECK(service.begin());
    const portus::CancelChainRequest request{"c-1", "1", "x-1", "not needed"};
    const auto reply = [&](const portus::CancelChainReply& answer) { service.note([&] { service.replies.push_back(answer); }); };
    LAPILLI_CHECK(!service.chains->cancel(kPeer, request, reply));
    LAPILLI_CHECK(service.until([&] { return service.replies.size() == 1 && service.stopped.size() == 1; }));
    LAPILLI_CHECK(service.replies.at(0).disposition == portus::CancelDisposition::requested);
    LAPILLI_CHECK_EQ(service.stopped.at(0), std::string("1"));
    LAPILLI_CHECK(service.chains->change(kKey, [](portus::ChainTree& tree, std::int64_t at) { (void)tree.confirm_cancelled("1", UnitEffect::none, at); }));
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 1; }));
    LAPILLI_CHECK(service.envelope(0).state == ChainState::cancelled);
    const auto unknown = service.chains->cancel({"actio", ""}, request, reply);
    LAPILLI_CHECK(unknown == ChainError::not_found);
}

LAPILLI_TEST("chain: a row no one can read, or of an operation that is gone, refuses its request until it is too old") {
    db::SharedDatabase database(":memory:", true);
    {
        Service service(database);
        service.chains->start();
        (void)service.ask(1);
        LAPILLI_CHECK(service.until([&] { return service.started.size() == 1; }));
        (void)service.ask(2, kDigest, "c-2");
        LAPILLI_CHECK(service.until([&] { return service.started.size() == 2; }));
    }
    database.with([](db::Database& db) { db.run("UPDATE process_chains SET record = '{\"service\":' WHERE chain = 'c-1'"); });
    {
        Service service(database);
        service.chains->start();
        const auto refused = service.ask(1);
        LAPILLI_CHECK(refused.kind == ChainAdmission::Kind::refused && refused.error == ChainError::unavailable);
        LAPILLI_CHECK(service.chains->read(kPeer, {"c-1", "1", 0}, to(2)) == ChainError::unavailable);
        LAPILLI_CHECK(service.ask(3, kDigest, "c-2").kind == ChainAdmission::Kind::existing);
        LAPILLI_CHECK_EQ(service.logged.size(), std::size_t{1});
    }
    {
        auto next = operation();
        next.contract_version = 2;
        Service service(database, {next});
        service.chains->start();
        LAPILLI_CHECK_EQ(service.logged.size(), std::size_t{2});
        LAPILLI_CHECK(service.ask(1).error == ChainError::version_unsupported);
    }
    {
        Service service(database, {});
        service.now = kStart + operation().timeout_ms + portus::kChainIdentityMs;
        service.chains->start();
        LAPILLI_CHECK(soon([&] { return service.rows() == 1; }));
    }
    Service service(database);
    service.now = kStart + portus::kChainMaxMs + portus::kChainIdentityMs;
    service.chains->start();
    LAPILLI_CHECK(service.logged.empty());
    LAPILLI_CHECK(service.ask(1).kind == ChainAdmission::Kind::started);
}

LAPILLI_TEST("chain: an operation that is not durable leaves no row, and stop() waits for nothing") {
    db::SharedDatabase database(":memory:", true);
    Service service(database, {operation(false)});
    service.chains->start();
    (void)service.ask(1);
    LAPILLI_CHECK(service.until([&] { return service.started.size() == 1; }));
    (void)service.begin();
    (void)service.finish();
    LAPILLI_CHECK(service.until([&] { return service.sent.size() == 1; }));
    LAPILLI_CHECK_EQ(service.rows(), std::size_t{0});
    service.chains->stop();
    LAPILLI_CHECK(service.ask(2).error == ChainError::unavailable);
}

LAPILLI_TEST("chain: while another process owns the ledger every chain is refused and its chains are left alone; then they are read back") {
    const test::TempDir dir;
    const auto lock = dir.file("chains.lock");
    db::SharedDatabase database(":memory:", true);
    auto first = std::make_unique<Service>(database, std::vector{operation()}, lock);
    first->chains->start();
    (void)first->ask(1);
    LAPILLI_CHECK(first->until([&] { return first->started.size() == 1; }));
    LAPILLI_CHECK(first->begin());

    Service second(database, {operation()}, lock);
    second.chains->start();
    const auto refused = second.ask(1);
    LAPILLI_CHECK(refused.kind == ChainAdmission::Kind::refused && refused.error == ChainError::unavailable);
    LAPILLI_CHECK(second.ask(2, kDigest, "c-2").error == ChainError::unavailable);
    LAPILLI_CHECK(second.chains->read(kPeer, {"c-1", "1", 0}, to(3)) == ChainError::unavailable);
    LAPILLI_CHECK(second.chains->cancel(kPeer, {"c-1", "1", "x-1", "not needed"}, [](const portus::CancelChainReply&) {}) == ChainError::unavailable);
    // Whether it is kept cannot be told: accept() has the answer.
    LAPILLI_CHECK(second.chains->known(kKey));
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    LAPILLI_CHECK(second.until([&] { return second.logged.size() == 1; }));

    // The first goes on to its end, and the last thing it saved is what the second reads back.
    LAPILLI_CHECK(first->finish());
    LAPILLI_CHECK(first->until([&] { return first->sent.size() == 1; }));
    LAPILLI_CHECK(first->envelope(0).state == ChainState::succeeded);
    (void)first->ask(2, kDigest, "c-2");
    LAPILLI_CHECK(first->until([&] { return first->started.size() == 2; }));
    first.reset();
    LAPILLI_CHECK(soon([&] { return !second.chains->read(kPeer, {"c-1", "1", 0}, to(4)); }));
    LAPILLI_CHECK(second.until([&] { return second.sent.size() == 1; }));
    LAPILLI_CHECK(second.envelope(0).state == ChainState::succeeded);
    LAPILLI_CHECK(!second.chains->read(kPeer, {"c-2", "1", 0}, to(5)));
    LAPILLI_CHECK(second.until([&] { return second.sent.size() == 2; }));
    LAPILLI_CHECK(second.envelope(1).state == ChainState::failed);
    LAPILLI_CHECK(second.ask(6, kDigest, "c-3").kind == ChainAdmission::Kind::started);
}

#ifndef _WIN32
LAPILLI_TEST("chain: once the lock is gone nothing is saved, started or sent any more") {
    // Windows does not let an open file go.
    const test::TempDir dir;
    const std::string file = dir.file("chains.lock");
    db::SharedDatabase database(":memory:", true);
    Service service(database, {operation()}, file);
    service.chains->start();
    (void)service.ask(1);
    LAPILLI_CHECK(service.until([&] { return service.started.size() == 1; }));
    const auto saved = service.saved_seq();
    std::filesystem::remove(lapilli::fs::from_utf8(file));
    LAPILLI_CHECK(service.begin());
    (void)service.ask(2, kDigest, "c-2");
    LAPILLI_CHECK(service.until([&] { return service.logged.size() == 1; }));
    LAPILLI_CHECK(service.ask(3, kDigest, "c-3").error == ChainError::unavailable);
    LAPILLI_CHECK(!service.finish());
    service.chains->stop();
    LAPILLI_CHECK_EQ(service.saved_seq(), saved);
    LAPILLI_CHECK_EQ(service.rows(), std::size_t{1});
    LAPILLI_CHECK(service.sent.empty() && service.started.size() == 1);
}
#endif
