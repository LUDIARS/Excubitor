// Domain: service-chain
// What Concordia asks for over Celeritas (spec/interface/service-execute.md): an operation answered in time, one that goes on
// and is pushed, one read again after a cut or a restart, and what is refused. The keys are made here and thrown away.
#include "chain/capabilities.hpp"
#include "chain/service_node.hpp"
#include "db/excubitor_schema.hpp"
#include "support/fake_authority.hpp"
#include "support/fake_supervisor.hpp"
#include "support/service_entrance.hpp"
#include "support/test_support.hpp"
#include "support/throwaway_identity.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>
#include <portus/cbor.hpp>
#include <portus/util.hpp>

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

using namespace excubitor;
using portus::Json;

namespace {

/** Long enough for any machine: a test never waits for this to pass. */
constexpr std::chrono::seconds kLong{60};
using test::now_ms;

const celeritas::Identity& identity_of(const std::string& service) {
    static std::map<std::string, celeritas::Identity> made;
    const auto found = made.find(service);
    return found != made.end() ? found->second : made.emplace(service, test::throwaway_identity()).first->second;
}
std::string key_of(const std::string& service) { return celeritas::public_key_sha256(identity_of(service).certificate_pem).value(); }

/** Who is registered: Concordia as it should be, a service without the scope, and one with a name that is the screens'. */
test::FakeAuthority::Members members() {
    return {{"excubitor", {.key = key_of("excubitor"), .may_call = {}, .scopes = {}}},
            {"concordia", {.key = key_of("concordia"), .may_call = {"excubitor"}, .scopes = {"service:control"}}},
            {"memoria", {.key = key_of("memoria"), .may_call = {"excubitor"}, .scopes = {"service:control"}}},
            {"browser", {.key = key_of("browser"), .may_call = {"excubitor"}, .scopes = {"service:control"}}}};
}

void eventually(const std::function<bool()>& holds) {
    const auto end = std::chrono::steady_clock::now() + kLong;
    while (!holds() && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    LAPILLI_CHECK(holds());
}

/** What came for one request, in the order it came: envelopes, "error <code>" or "lost". */
class Heard {
public:
    struct Frame {
        Json body;
        std::string note;
    };
    void add(Frame frame) {
        {
            std::lock_guard lock(mutex_);
            frames_.push_back(std::move(frame));
        }
        came_.notify_all();
    }
    Frame next() {
        std::unique_lock lock(mutex_);
        LAPILLI_CHECK(came_.wait_for(lock, kLong, [this] { return !frames_.empty(); }));
        if (frames_.empty()) return {Json(), "nothing"};
        auto out = std::move(frames_.front());
        frames_.pop_front();
        return out;
    }
    [[nodiscard]] bool quiet() {
        std::lock_guard lock(mutex_);
        return frames_.empty();
    }
    /** The envelope that ends the chain. */
    Json last() {
        while (true) {
            auto frame = next();
            LAPILLI_CHECK_EQ(frame.note, std::string());
            if (!frame.note.empty() || frame.body.at("chainState").as_string() != "pending") return frame.body;
        }
    }

    /** The request, for `replaces`. */
    celeritas::Peer::Ticket ticket = 0;

private:
    std::mutex mutex_;
    std::condition_variable came_;
    std::deque<Frame> frames_;
};

/** One service that asks. */
struct Caller {
    Caller(const std::string& service, const std::string& name, const test::FakeAuthority& cernere) : name_(service), cernere_(cernere) {
        celeritas::NodeOptions options;
        options.service = service;
        options.identity = identity_of(service);
        options.local = false;
        options.peer_check = [known = key_of("excubitor")](const celeritas::PeerKey& key) { return key.sha256 == known ? std::optional<std::string>("excubitor") : std::nullopt; };
        node = celeritas::Node::start(std::move(options)).node;
        peer.emplace(node->peer({.service = "excubitor", .local_name = name}));
    }

    std::shared_ptr<Heard> send(std::uint16_t operation, const Json& params, const std::string& credential = "", const std::string& subject = "",
                                const std::vector<celeritas::Peer::Ticket>& replaces = {}) const {
        const auto heard = std::make_shared<Heard>();
        const auto envelope = [heard](const Json& body) {
            const bool pending = body.at("chainState").as_string() == "pending";
            heard->add({body, ""});
            return pending ? celeritas::Next::Pending : celeritas::Next::Finished;
        };
        celeritas::Outgoing request;
        request.operation = operation;
        request.contract_version = operation >= portus::kReadChainOperation ? portus::kChainContractVersion : chain::kServiceContractVersion;
        request.service_auth = credential.empty() ? cernere_.credential(name_, "excubitor") : credential;
        request.subject_auth = subject;
        request.params = portus::cbor_encode(params).bytes.value();
        heard->ticket = peer->send(std::move(request), kLong,
                   {.response = envelope,
                    .error = [heard](const celeritas::Refused& refused) { heard->add({Json(), "error " + refused.message + (refused.retryable ? " again" : "")}); },
                    .push = envelope,
                    .lost = [heard](celeritas::Lost lost, const std::string&) { heard->add({Json(), std::string(celeritas::to_string(lost))}); }},
                   replaces);
        return heard;
    }
    /** The refusal, or the whole body. */
    std::string note(std::uint16_t operation, const Json& params, const std::string& credential = "", const std::string& subject = "") const {
        const auto frame = send(operation, params, credential, subject)->next();
        return frame.note.empty() ? frame.body.dump() : frame.note;
    }

    std::unique_ptr<celeritas::Node> node;
    std::optional<celeritas::Peer> peer;

private:
    std::string name_;
    const test::FakeAuthority& cernere_;
};

/** The fingerprint of a key that nobody has. */
const std::string kOtherKey(64, '0');

struct Fixture {
    test::TempDir dir;
    /** No two runs on one machine meet. */
    std::string name = "ex-test-" + lapilli::crypto::random_hex(6);
    test::FakeAuthority cernere{identity_of("cernere"), name + "-cr", members()};
    std::unique_ptr<db::SharedDatabase> database;
    test::Supervisor supervisor;
    std::unique_ptr<test::ServiceEntrance> service;

    Fixture() {
        const std::string path = dir.file("excubitor.sqlite");
        {
            db::Database create(path, true);
            db::ensure_excubitor_schema(create);
        }
        database = std::make_unique<db::SharedDatabase>(path);
        open();
    }
    void open() { service = entrance(name); }
    /** The entrance with a supervisor the test speaks for, once it knows who may come in. */
    std::unique_ptr<test::ServiceEntrance> entrance(const std::string& own_name) {
        test::EntranceOptions options;
        // As while Cernere changes its key: the one it has now is the second.
        options.link = {.private_key = identity_of("excubitor").private_key_pem, .authority_keys = {kOtherKey, cernere.key()}, .authority_url = {},
                        .client_id = test::FakeAuthority::client_id("excubitor"), .client_secret = test::FakeAuthority::client_secret("excubitor")};
        options.names = {.own = own_name, .authority = name + "-cr"};
        options.lock_path = dir.file("chains.lock");
        options.services = R"({"services":[{"code":"alpha"},{"code":"off","disabled":true},{"code":"excubitor"}]})";
        options.request = [this](const auto& request, const auto& units, const auto& client) { return supervisor(request, units, client); };
        auto out = std::make_unique<test::ServiceEntrance>(*database, std::move(options));
        eventually([&] { return out->revision() == cernere.revision(); });
        return out;
    }
    [[nodiscard]] Caller caller(const std::string& service, const std::string& to = "") const { return {service, to.empty() ? name : to, cernere}; }
    /** Changes the register and waits until the entrance goes by it. */
    void registered(const std::function<void(test::FakeAuthority::Members&)>& change) {
        cernere.change(change);
        eventually([&] { return service->revision() == cernere.revision(); });
    }
};

Json person() { return Json::object({{"by", "person"}, {"root", "run-1"}, {"run", "run-1"}, {"step", "start"}, {"entry", "confirm"}}); }

/** An Execute that holds in every way; the changes come before `inputHash` is made. */
struct Asked {
    std::string action = "restart";
    Json args = Json::object({{"code", "alpha"}});
    std::string chain = "c-1";
    std::string kick = "k-1";
    std::string idem = "run-1.start";
    Json origin = person();
    int unit_limit = 7;
    int attempt = 1;
    std::int64_t accept_in_ms = 60'000;
    std::int64_t wait_ms = 1;

    [[nodiscard]] Json pin() const {
        return Json::object({{"service", "excubitor"}, {"subject", "service." + action}, {"version", "1.0.0"}, {"revision", 1}, {"declRev", chain::capabilities_revision()}, {"contractVersion", 2}});
    }
    [[nodiscard]] Json context() const { return Json::object({{"tenant", "t"}, {"project", "p"}, {"chain", chain}, {"call", "1.1"}, {"unitLimit", unit_limit}}); }
    [[nodiscard]] Json target() const { return Json::object({{"pin", pin()}, {"kick", kick}, {"attempt", attempt}}); }
    [[nodiscard]] Json execute(const std::string& requester = "concordia") const {
        const std::string hash = excubitor::chain::cbor_sha256(Json::object({{"tenant", "t"}, {"project", "p"}, {"requester", requester}, {"subject", "service"}, {"run", origin.at("run")}, {"step", origin.at("step")}, {"pin", pin()}, {"args", args}}));
        Json out = Json::object({{"ctx", context()}, {"target", target()}, {"origin", origin}, {"idem", idem}, {"inputHash", hash}, {"args", args},
                                 {"acceptBy", portus::iso_time(now_ms() + accept_in_ms)}, {"deadline", portus::iso_time(now_ms() + 2'460'000)}, {"waitMs", wait_ms}});
        if (attempt > 1) out.set("previousKick", "k-0");
        return out;
    }
    /** GetStatus, GetResult or, with more, Cancel. */
    [[nodiscard]] Json query(const Json& more = Json::object()) const {
        Json out = Json::object({{"ctx", context()}, {"target", target()}});
        for (const auto& [key, value] : more.members()) out.set(key, value);
        return out;
    }
};

const char* const kStopped = R"({"state":"completed","payload":{"kind":"service-operation","value":{"code":"alpha","action":"stop","changed":false,"running":false,"pid":null,"git_hash":null,"health":null,
    "units":[{"name":"check","status":"succeeded","effect":"none"}]}}})";
const char* const kRestarted = R"({"state":"completed","payload":{"kind":"service-operation","value":{"code":"alpha","action":"restart","changed":true,"running":true,"pid":42,"git_hash":"1cab84038a6d","health":"ok",
    "units":[{"name":"spawn","status":"succeeded","effect":"committed","result":{"pid":42}},{"name":"health-check","status":"succeeded","effect":"none"}]}}})";

/** CBOR has an order of its own for the keys. */
std::string sorted(const Json& value) {
    auto members = value.members();
    std::ranges::sort(members, {}, &Json::Member::first);
    return Json::from_members(std::move(members)).dump();
}
std::string status_of(const Json& envelope) { return envelope.at("data").at("snapshot").at("status").as_string(); }

} // namespace

LAPILLI_TEST("the declaration built in is the one in the interface definition, and what it promises is what the chains do") {
    const auto file = Json::parse(lapilli::fs::read_file(lapilli::fs::from_utf8(std::string(EXCUBITOR_NATIVE_FIXTURES) + "/../../../spec/interface/capabilities.json"), 1 << 20).bytes);
    LAPILLI_CHECK(chain::capabilities() == file);
    LAPILLI_CHECK_EQ(chain::capabilities_revision().size(), std::size_t(64));
    LAPILLI_CHECK_EQ(file.at("answers").items().size(), std::size_t(3));
    for (const auto& operation : chain::service_operations()) {
        const std::string name = "service." + operation.root_name.substr(std::string("service-").size());
        const auto* answer = chain::capability(name);
        LAPILLI_CHECK(answer != nullptr);
        const Json& exec = answer->at("exec");
        LAPILLI_CHECK_EQ(exec.at("waitMs").as_number(), static_cast<double>(operation.wait_ms));
        LAPILLI_CHECK_EQ(exec.at("timeoutMs").as_number(), static_cast<double>(operation.timeout_ms));
        LAPILLI_CHECK_EQ(exec.at("retainMs").as_number(), static_cast<double>(operation.retain_ms));
        LAPILLI_CHECK_EQ(exec.at("cancel").as_string(), std::string(operation.cancellable ? "cooperative" : "none"));
    }
    LAPILLI_CHECK(chain::capability("service.fly") == nullptr);
}

LAPILLI_TEST("an Execute has to be right in every key, whoever began it") {
    const auto good = [](const Json& origin) {
        Asked asked;
        asked.origin = origin;
        return chain::parse_execute(asked.execute()).problem;
    };
    const auto flow = [](const char* by) { return Json::object({{"by", by}, {"root", "r"}, {"parent", "q"}, {"run", "run-1"}, {"step", "s"}, {"flow", "release"}, {"flowRev", 3}}); };
    LAPILLI_CHECK_EQ(good(person()), std::string());
    LAPILLI_CHECK_EQ(good(flow("flow")) + good(flow("session")), std::string());
    auto service = person();
    service.set("by", "service");
    LAPILLI_CHECK_EQ(good(service), std::string());
    auto mixed = person();
    mixed.set("flow", "release");
    LAPILLI_CHECK_EQ(good(mixed), std::string("origin has an unknown key"));
    auto other_root = person();
    other_root.set("root", "elsewhere");
    LAPILLI_CHECK_EQ(good(other_root), std::string("origin.root is not the run"));
    auto entry = flow("flow");
    entry.set("entry", "confirm");
    LAPILLI_CHECK(!good(entry).empty());
    LAPILLI_CHECK(!good(flow("someone")).empty());

    const auto changed = [](const std::string& key, Json value) {
        auto params = Asked().execute();
        params.set(key, std::move(value));
        return chain::parse_execute(params).problem;
    };
    LAPILLI_CHECK_EQ(changed("more", 1), std::string("$ has an unknown key"));
    LAPILLI_CHECK_EQ(changed("waitMs", 0), std::string("$.waitMs is not an integer in the range"));
    LAPILLI_CHECK_EQ(changed("acceptBy", "2026-12-26T00:00:00Z"), std::string("$.acceptBy is not a time"));
    LAPILLI_CHECK_EQ(changed("deadline", "2026-12-26T00:00:00.000Z"), std::string("$.acceptBy is after the deadline"));
    LAPILLI_CHECK_EQ(changed("previousKick", "k-1"), std::string("$.previousKick is the kick itself"));
    LAPILLI_CHECK_EQ(changed("idem", "a b"), std::string("$.idem has the wrong form"));
    LAPILLI_CHECK_EQ(changed("ctx", Json()), std::string("$.ctx is not a map"));
    LAPILLI_CHECK(!chain::parse_execute(Json()).value);
}

LAPILLI_TEST("Concordia: what ends in time is one answer with its result") {
    Fixture fixture;
    fixture.supervisor.answer = [](const auto&) { return lapilli::json::parse(kStopped); };
    const Caller concordia = fixture.caller("concordia");
    Asked asked;
    asked.action = "stop";
    asked.unit_limit = 3;
    asked.wait_ms = 60'000;
    const auto frame = concordia.send(chain::kExecute, asked.execute())->next();
    LAPILLI_CHECK_EQ(frame.note, std::string());
    const Json& snapshot = frame.body.at("data").at("snapshot");
    const Json& result = frame.body.at("data").at("result");
    LAPILLI_CHECK_EQ(frame.body.at("chain").as_string() + " " + frame.body.at("call").as_string(), std::string("c-1 1.1"));
    LAPILLI_CHECK_EQ(snapshot.at("status").as_string(), std::string("succeeded"));
    LAPILLI_CHECK(snapshot.at("resultId") == result.at("id"));
    LAPILLI_CHECK_EQ(result.at("outcome").as_string() + " " + sorted(result.at("refs")) + " " + result.at("effect").as_string(),
                     std::string(R"(unchanged {"changed":false,"code":"alpha","running":false} none)"));
    LAPILLI_CHECK_EQ(sorted(result.at("origin")) + result.at("entities").dump(), std::string(R"({"by":"kick","kick":"k-1"}[])"));
    const auto requests = fixture.supervisor.requests(1);
    LAPILLI_CHECK_EQ(requests.at(0).code + " " + requests.at(0).action + " " + requests.at(0).actor, std::string("alpha stop concordia:person:confirm"));
}

LAPILLI_TEST("Concordia: what takes longer is pending, and every step is pushed until the result") {
    Fixture fixture;
    const Caller concordia = fixture.caller("concordia");
    Asked asked;
    asked.args.set("build", "never");
    const auto heard = concordia.send(chain::kExecute, asked.execute());
    const Json first = heard->next().body;
    LAPILLI_CHECK_EQ(first.at("chainState").as_string(), std::string("pending"));
    LAPILLI_CHECK(first.at("data").find("result") == nullptr);
    LAPILLI_CHECK(fixture.supervisor.requests(1).at(0).built);

    fixture.supervisor.tell(R"([{"name":"check","status":"succeeded","effect":"none"},{"name":"stop-process","status":"running"}])");
    Json seen;
    while (true) {
        seen = heard->next().body;
        LAPILLI_CHECK_EQ(seen.at("chainState").as_string(), std::string("pending"));
        const auto& rows = seen.at("trace").items();
        if (std::ranges::any_of(rows, [](const Json& row) { return row.at("name").as_string() == "check" && row.at("status").as_string() == "succeeded"; })) break;
    }
    LAPILLI_CHECK_EQ(status_of(seen) + " " + seen.at("data").at("snapshot").at("effect").as_string(), std::string("running unknown"));
    fixture.supervisor.tell(R"([{"name":"stop-process","status":"succeeded","effect":"committed"}])");
    fixture.supervisor.tell(kRestarted);
    const Json last = heard->last();
    const Json& result = last.at("data").at("result");
    LAPILLI_CHECK_EQ(result.at("outcome").as_string() + " " + sorted(result.at("refs")),
                     std::string(R"(restarted {"changed":true,"code":"alpha","git-hash":"1cab84038a6d","health":"ok","pid":42,"running":true})"));
    LAPILLI_CHECK_EQ(result.at("effect").as_string(), std::string("committed"));

    // Read again by its kick, and through the chain with everything seen.
    const auto status = Json::parse(concordia.note(chain::kGetStatus, asked.query()));
    LAPILLI_CHECK(status.at("data").at("snapshot").at("execution") == last.at("data").at("snapshot").at("execution"));
    LAPILLI_CHECK_EQ(status.at("data").at("chain").as_string() + " " + status.at("data").at("call").as_string(), std::string("c-1 1.1"));
    const auto again = Json::parse(concordia.note(chain::kGetResult, asked.query(Json::object({{"resultId", result.at("id")}}))));
    LAPILLI_CHECK(again.at("data").at("result") == result);
    LAPILLI_CHECK_EQ(concordia.note(chain::kGetResult, asked.query(Json::object({{"resultId", "other"}}))), std::string("error PRECONDITION_FAILED"));
    LAPILLI_CHECK_EQ(concordia.note(chain::kGetStatus, asked.query(Json::object({{"minSeq", 1000}}))), std::string("error NOT_READY again"));
    const Json read = concordia.send(portus::kReadChainOperation, Json::object({{"chain", "c-1"}, {"call", "1.1"}, {"afterSeq", last.at("seq")}}))->next().body;
    LAPILLI_CHECK(read.at("data").at("result") == result);
    const Json cancel = Json::object({{"execution", status.at("data").at("snapshot").at("execution")}, {"cancelId", "x"}, {"expectedSeq", 1}, {"validUntil", portus::iso_time(now_ms())}, {"reason", "user-request"}});
    LAPILLI_CHECK_EQ(Json::parse(concordia.note(chain::kCancel, asked.query(cancel))).at("data").at("disposition").as_string(), std::string("already-terminal"));
}

LAPILLI_TEST("Concordia: after a cut the rest is read on a new connection, and nothing is done twice") {
    Fixture fixture;
    const Asked asked;
    const Json execute = asked.execute();
    std::uint64_t seq = 0;
    {
        const Caller concordia = fixture.caller("concordia");
        const auto heard = concordia.send(chain::kExecute, execute);
        while (status_of(heard->next().body) != "running") {}
        (void)fixture.supervisor.requests(1);
        const Json now = concordia.send(portus::kReadChainOperation, Json::object({{"chain", "c-1"}, {"call", "1.1"}, {"afterSeq", 0}}))->next().body;
        seq = static_cast<std::uint64_t>(now.at("seq").as_number());
    }
    const Caller concordia = fixture.caller("concordia");
    // Its own row is not among the new ones, and the snapshot still says how it stands.
    const auto heard = concordia.send(portus::kReadChainOperation, Json::object({{"chain", "c-1"}, {"call", "1.1"}, {"afterSeq", seq}}));
    const Json first = heard->next().body;
    LAPILLI_CHECK_EQ(first.at("trace").items().size(), std::size_t(0));
    LAPILLI_CHECK_EQ(status_of(first), std::string("running"));
    LAPILLI_CHECK_EQ(concordia.note(chain::kGetResult, asked.query()), std::string("error NOT_READY again"));
    LAPILLI_CHECK_EQ(concordia.note(portus::kCancelChainOperation, Json::object({{"chain", "c-1"}, {"call", "1.1"}, {"cancelId", "x"}, {"reason", "user-request"}})), std::string("error CHAIN_CANCEL_UNSUPPORTED"));

    // The same request joins; its answers go there from now on.
    const auto joined = concordia.send(chain::kExecute, execute);
    LAPILLI_CHECK_EQ(status_of(joined->next().body), std::string("running"));
    fixture.supervisor.tell(kRestarted);
    LAPILLI_CHECK_EQ(status_of(joined->last()), std::string("succeeded"));
    LAPILLI_CHECK_EQ(fixture.supervisor.requests(1).size(), std::size_t(1));
}

LAPILLI_TEST("Concordia: the rest moves to a later request on the same connection, over and over, while it is being pushed") {
    Fixture fixture;
    const Caller concordia = fixture.caller("concordia");
    Asked asked;
    auto heard = concordia.send(chain::kExecute, asked.execute());
    LAPILLI_CHECK_EQ(heard->next().note, std::string());
    (void)fixture.supervisor.requests(1);
    const std::vector<const char*> steps{R"([{"name":"check","status":"running"}])", R"([{"name":"check","status":"succeeded","effect":"none"}])",
                                         R"([{"name":"stop-process","status":"running"}])", R"([{"name":"stop-process","status":"succeeded","effect":"committed"}])"};
    for (std::size_t turn = 0; turn < 40; ++turn) {
        if (turn % 10 == 0) fixture.supervisor.tell(steps.at(turn / 10));
        const auto before = heard;
        heard = concordia.send(portus::kReadChainOperation, Json::object({{"chain", "c-1"}, {"call", "1.1"}, {"afterSeq", 0}}), "", "", {before->ticket});
        const auto answer = heard->next();
        LAPILLI_CHECK_EQ(answer.note, std::string());
        if (!answer.note.empty()) return;
        // The one before hears nothing after the answer; a connection that ended would tell it.
        while (!before->quiet()) LAPILLI_CHECK_EQ(before->next().note, std::string());
    }
    fixture.supervisor.tell(kRestarted);
    LAPILLI_CHECK_EQ(status_of(heard->last()), std::string("succeeded"));
    LAPILLI_CHECK_EQ(fixture.supervisor.requests(1).size(), std::size_t(1));
}

LAPILLI_TEST("Concordia: the same names for something else are a conflict") {
    Fixture fixture;
    fixture.supervisor.answer = [](const auto&) { return lapilli::json::parse(kRestarted); };
    const Caller concordia = fixture.caller("concordia");
    LAPILLI_CHECK_EQ(status_of(concordia.send(chain::kExecute, Asked().execute())->last()), std::string("succeeded"));
    const auto note = [&](const Asked& asked) { return concordia.note(chain::kExecute, asked.execute()); };
    Asked args;
    args.args.set("build", "never");
    Asked kick;
    kick.kick = "k-2";
    Asked chain;
    chain.chain = "c-2";
    Asked only_chain;
    only_chain.kick = "k-3";
    only_chain.idem = "other";
    for (const auto& each : {args, kick, chain, only_chain}) LAPILLI_CHECK_EQ(note(each), std::string("error IDEM_CONFLICT"));
    LAPILLI_CHECK_EQ(fixture.supervisor.requests(1).size(), std::size_t(1));
    // A new operation has new names all over.
    only_chain.chain = "c-3";
    LAPILLI_CHECK_EQ(status_of(concordia.send(chain::kExecute, only_chain.execute())->last()), std::string("succeeded"));
}

LAPILLI_TEST("Concordia: what is refused before anything is taken") {
    Fixture fixture;
    const Caller concordia = fixture.caller("concordia");
    const auto note = [&](const std::function<void(Asked&)>& change) {
        Asked asked;
        change(asked);
        return concordia.note(chain::kExecute, asked.execute());
    };
    LAPILLI_CHECK_EQ(note([](Asked& asked) { asked.args.set("code", "none"); }), std::string("error PRECONDITION_FAILED"));
    LAPILLI_CHECK_EQ(note([](Asked& asked) { asked.args.set("code", "off"); }), std::string("error PRECONDITION_FAILED"));
    LAPILLI_CHECK_EQ(note([](Asked& asked) { asked.attempt = 2; }), std::string("error PRECONDITION_FAILED"));
    LAPILLI_CHECK_EQ(note([](Asked& asked) { asked.args.set("code", "excubitor"); }), std::string("error FORBIDDEN"));
    LAPILLI_CHECK_EQ(note([](Asked& asked) { asked.args.set("force", true); }), std::string("error args is not what the function needs"));
    LAPILLI_CHECK_EQ(note([](Asked& asked) { asked.action = "fly"; }), std::string("error PIN_MISMATCH"));
    LAPILLI_CHECK_EQ(note([](Asked& asked) { asked.accept_in_ms = -1'000; }), std::string("error EXPIRED"));
    LAPILLI_CHECK_EQ(note([](Asked& asked) { asked.unit_limit = 6; }), std::string("error CHAIN_LIMIT_EXCEEDED"));
    LAPILLI_CHECK_EQ(concordia.note(chain::kExecute, Asked().execute("someone")), std::string("error inputHash is not that of the request"));
    LAPILLI_CHECK_EQ(concordia.note(chain::kExecute, Asked().execute(), "wrong").substr(0, 6), std::string("error "));
    LAPILLI_CHECK_EQ(concordia.note(chain::kExecute, Asked().execute(), "", "a-user").substr(0, 6), std::string("error "));
    LAPILLI_CHECK_EQ(concordia.note(chain::kGetStatus, Asked().query()), std::string("error NOT_FOUND"));
    LAPILLI_CHECK_EQ(concordia.note(portus::kReadChainOperation, Json::object({{"chain", "c-1"}, {"call", "1.1"}, {"afterSeq", 0}})), std::string("error CHAIN_NOT_FOUND"));
    // None of them kept a name for itself.
    fixture.supervisor.answer = [](const auto&) { return lapilli::json::parse(kRestarted); };
    LAPILLI_CHECK_EQ(status_of(concordia.send(chain::kExecute, Asked().execute())->last()), std::string("succeeded"));
    LAPILLI_CHECK_EQ(fixture.supervisor.requests(1).size(), std::size_t(1));

    const Json describe = Json::object({{"ctx", Asked().context()}, {"service", "excubitor"}});
    const auto declared = Json::parse(concordia.note(chain::kDescribe, describe));
    LAPILLI_CHECK_EQ(chain::cbor_sha256(declared.at("data").at("catalog")), chain::capabilities_revision());
    LAPILLI_CHECK_EQ(declared.at("data").at("declRev").as_string(), chain::capabilities_revision());
    auto other = describe;
    other.set("wantedRev", std::string(64, '0'));
    LAPILLI_CHECK_EQ(concordia.note(chain::kDescribe, other), std::string("error VERSION_UNSUPPORTED"));
}

LAPILLI_TEST("only a registered service comes in, and only Concordia may ask") {
    Fixture fixture;
    LAPILLI_CHECK_EQ(fixture.caller("memoria").note(chain::kExecute, Asked().execute("memoria")), std::string("error FORBIDDEN"));
    // A key no one registered, and one registered for a name that is the screens'.
    LAPILLI_CHECK_EQ(fixture.caller("stranger").note(chain::kExecute, Asked().execute()).find("error"), std::string::npos);
    LAPILLI_CHECK_EQ(fixture.caller("browser").note(chain::kExecute, Asked().execute()).find("error"), std::string::npos);
    LAPILLI_CHECK(fixture.supervisor.requests(0).empty());
}

LAPILLI_TEST("each request shows a credential of its own caller for this service, and what Cernere takes back counts at once") {
    Fixture fixture;
    const Caller concordia = fixture.caller("concordia");
    const Json describe = Json::object({{"ctx", Asked().context()}, {"service", "excubitor"}});
    const auto note = [&](const std::string& credential) { return concordia.note(chain::kDescribe, describe, credential).substr(0, 5); };
    const auto made = [&](const std::string& from, const std::string& to, const std::function<void(Json&)>& change = {}) { return fixture.cernere.credential(from, to, change); };
    LAPILLI_CHECK_EQ(note(made("concordia", "excubitor")), std::string("{\"dat"));
    LAPILLI_CHECK_EQ(note(made("concordia", "memoria")), std::string("error"));
    LAPILLI_CHECK_EQ(note(made("memoria", "excubitor")), std::string("error"));
    LAPILLI_CHECK_EQ(note(made("concordia", "excubitor", [](Json& claims) { claims.set("gen", 2); })), std::string("error"));
    LAPILLI_CHECK_EQ(note(made("concordia", "excubitor", [](Json& claims) { claims.set("exp", portus::iso_time(now_ms() - 1)); })), std::string("error"));
    LAPILLI_CHECK_EQ(note(made("concordia", "excubitor", [](Json& claims) { claims.set("cnf", Json::object({{"spki", key_of("memoria")}})); })), std::string("error"));

    // Without the scope it still reads the declaration, and starts nothing.
    fixture.registered([](auto& members) { members.at("concordia").scopes = {"schedule:read"}; });
    LAPILLI_CHECK_EQ(note(""), std::string("{\"dat"));
    LAPILLI_CHECK_EQ(concordia.note(chain::kExecute, Asked().execute()), std::string("error FORBIDDEN"));
    // A new secret at Cernere ends the credentials from before.
    const auto old = made("concordia", "excubitor");
    fixture.registered([](auto& members) { members.at("concordia").generation = 2; });
    LAPILLI_CHECK_EQ(note(old), std::string("error"));
    LAPILLI_CHECK_EQ(note(""), std::string("{\"dat"));
    // A key taken back is not let in again.
    fixture.registered([](auto& members) { members.erase("concordia"); });
    eventually([&] { return !concordia.peer->route(); });
    LAPILLI_CHECK_EQ(concordia.note(chain::kDescribe, describe).find("error"), std::string::npos);
    LAPILLI_CHECK(fixture.supervisor.requests(0).empty());
}

LAPILLI_TEST("the entrance stays shut until the settings have everything it needs") {
    const auto reason = [](const char* config) { return chain::read_service_link(lapilli::json::parse(config)).reason; };
    LAPILLI_CHECK_EQ(chain::read_service_link(std::nullopt).reason, std::string("serviceLink is not set"));
    LAPILLI_CHECK_EQ(reason(R"({"cloudflareAccess":{}})"), std::string("serviceLink is not set"));
    LAPILLI_CHECK_EQ(reason(R"({"serviceLink":{"privateKey":"k","clientId":"i","clientSecret":"s"}})"), std::string("serviceLink.cernereKey is missing"));
    const auto keys = [](const lapilli::Json& written) {
        const auto read = chain::read_service_link(lapilli::Json{{"serviceLink", {{"privateKey", "k"}, {"cernereKey", written}, {"clientId", "i"}, {"clientSecret", "s"}}}});
        return read.link ? lapilli::Json(read.link->authority_keys).dump() : read.reason;
    };
    const std::string own(64, 'a');
    LAPILLI_CHECK_EQ(keys(own), "[\"" + own + "\"]");
    LAPILLI_CHECK_EQ(keys(lapilli::Json::array({own})), "[\"" + own + "\"]");
    LAPILLI_CHECK_EQ(keys(lapilli::Json::array({own, kOtherKey})), "[\"" + own + "\",\"" + kOtherKey + "\"]");
    LAPILLI_CHECK_EQ(keys(lapilli::Json::array({own, own})), "[\"" + own + "\"]");
    for (const auto& empty : {lapilli::Json(""), lapilli::Json::array(), lapilli::Json(nullptr)}) LAPILLI_CHECK_EQ(keys(empty), std::string("serviceLink.cernereKey is missing"));
    for (const auto& wrong : {lapilli::Json("f"), lapilli::Json(std::string(64, 'A')), lapilli::Json(1), lapilli::Json::array({own, ""}), lapilli::Json::array({own, kOtherKey, std::string(64, 'b')})}) {
        LAPILLI_CHECK_EQ(keys(wrong), std::string("serviceLink.cernereKey is not one or two SHA-256 in lower-case hex"));
    }
    const auto read = chain::read_service_link(lapilli::json::parse(R"({"serviceLink":{"privateKey":"k","cernereKey":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef","cernereUrl":"wss://cernere.example/","clientId":"i","clientSecret":"s"}})"));
    LAPILLI_CHECK(read.link.has_value());
    LAPILLI_CHECK_EQ(read.link->authority_url, std::string("wss://cernere.example/"));
    chain::ServiceNode broken(*read.link, {}, [](const std::string&) {});
    LAPILLI_CHECK_THROWS(broken.open({}));
}

LAPILLI_TEST("Concordia: why an operation failed, in the words of the declaration") {
    Fixture fixture;
    const Caller concordia = fixture.caller("concordia");
    const auto failed = [&](const std::string& name, const std::string& answer) {
        Asked asked;
        asked.chain = asked.kick = asked.idem = name;
        const auto heard = concordia.send(chain::kExecute, asked.execute());
        fixture.supervisor.tell(answer);
        const Json result = heard->last().at("data").at("result");
        LAPILLI_CHECK(result.find("refs") == nullptr && result.find("outcome") == nullptr);
        return sorted(result.at("error")) + " " + result.at("effect").as_string();
    };
    LAPILLI_CHECK_EQ(failed("a", R"({"state":"failed","error":{"code":"SERVICE_BUSY","message":""}})"), std::string(R"({"kind":"service-busy","retryable":true} none)"));
    LAPILLI_CHECK_EQ(failed("b", R"({"state":"failed","error":{"code":"BUILD_FAILED","message":""},"payload":{"kind":"service-operation","value":{"code":"alpha","action":"restart","changed":false,"units":[
        {"name":"check","status":"succeeded","effect":"none"},{"name":"build","status":"failed","effect":"partial","error":{"kind":"build-failed","retryable":false}},{"name":"spawn","status":"skipped"}]}}})"),
                     std::string(R"({"kind":"build-failed","retryable":false} partial)"));
    // A reason no one declared becomes the one for that.
    LAPILLI_CHECK_EQ(failed("c", R"({"state":"failed","error":{"code":"X","message":""},"payload":{"kind":"service-operation","value":{"code":"alpha","action":"restart","changed":false,"units":[
        {"name":"check","status":"failed","effect":"none","error":{"kind":"something-new","retryable":true}}]}}})"),
                     std::string(R"({"kind":"supervisor-failed","retryable":false} none)"));
}

LAPILLI_TEST("Concordia: after a restart the operation reads as interrupted and is not done again") {
    Fixture fixture;
    const Json execute = Asked().execute();
    {
        const Caller concordia = fixture.caller("concordia");
        const auto heard = concordia.send(chain::kExecute, execute);
        while (status_of(heard->next().body) != "running") {}
        (void)fixture.supervisor.requests(1);
    }
    fixture.service.reset();
    fixture.open();
    const Caller concordia = fixture.caller("concordia");
    const Json last = concordia.send(chain::kExecute, execute)->last();
    LAPILLI_CHECK_EQ(sorted(last.at("data").at("result").at("error")) + " " + last.at("data").at("result").at("effect").as_string(), std::string(R"({"kind":"interrupted","retryable":false} unknown)"));
    LAPILLI_CHECK(Json::parse(concordia.note(chain::kGetResult, Asked().query())).at("data").at("result") == last.at("data").at("result"));
    LAPILLI_CHECK_EQ(fixture.supervisor.requests(1).size(), std::size_t(1));
}

LAPILLI_TEST("while another process owns the ledger only the declaration is answered") {
    Fixture fixture;
    const std::string name = fixture.name + "-b";
    const auto second = fixture.entrance(name);
    const Caller concordia = fixture.caller("concordia", name);
    LAPILLI_CHECK_EQ(concordia.note(chain::kExecute, Asked().execute()), std::string("error UNAVAILABLE again"));
    LAPILLI_CHECK_EQ(concordia.note(chain::kGetStatus, Asked().query()), std::string("error UNAVAILABLE again"));
    LAPILLI_CHECK_EQ(concordia.note(portus::kReadChainOperation, Json::object({{"chain", "c-1"}, {"call", "1.1"}, {"afterSeq", 0}})), std::string("error CHAIN_UNAVAILABLE again"));
    LAPILLI_CHECK_EQ(concordia.note(chain::kDescribe, Json::object({{"ctx", Asked().context()}, {"service", "excubitor"}})).substr(0, 5), std::string("{\"dat"));
    // Its owner ends, and this one takes over.
    fixture.service.reset();
    fixture.supervisor.answer = [](const auto&) { return lapilli::json::parse(kRestarted); };
    std::string answer = "error UNAVAILABLE again";
    while (answer == "error UNAVAILABLE again") answer = concordia.note(chain::kExecute, Asked().execute());
    LAPILLI_CHECK(answer.find("error") == std::string::npos);
}
