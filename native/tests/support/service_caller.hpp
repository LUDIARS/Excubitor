// Domain: test-environment
// Test-only Cr register and Concordia contract client shared by in-process and packaged tests.
#pragma once
#include "chain/capabilities.hpp"
#include "chain/service_node.hpp"
#include "support/fake_authority.hpp"
#include "chain/service_entrance.hpp"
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
using chain::now_ms;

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

std::string status_of(const Json& envelope) { return envelope.at("data").at("snapshot").at("status").as_string(); }

} // namespace
