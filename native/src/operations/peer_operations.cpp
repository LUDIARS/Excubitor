// Domain: federation
#include "operations/peer_operations.hpp"

#include "backend/catalog_state.hpp"
#include "chain/own_contract.hpp"
#include "common/json_fields.hpp"
#include "operations/operation_chains.hpp"
#include "operations/site_operations.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/url.hpp>

#include <algorithm>
#include <thread>
#include <vector>

namespace excubitor::operations {
namespace {

using federation::MeshClient;
using federation::PeerCallResult;
using portus::ChainTree;
using portus::UnitEffect;

/** The number the ledger keeps. */
constexpr std::uint16_t kRecorded = 16;
constexpr const char* kOperations = "/api/v1/federation/operations";
constexpr std::int64_t kRetainMs = 3'600'000;
/** `peer-operation`, `approve` and `remote`. */
constexpr std::size_t kOwnUnits = 3;

portus::Json value_of(const Json& value) { return portus::Json::parse(lapilli::json::stringify(value)); }

/** What the ledger and the screen may see of a request: not the token of Concordia's site. */
Json shown_of(const Request& request) { return Json{{"target", request.target.json()}, {"action", request.action}}; }

/** operation.request's `data`, out of what is known: the request, or the summary an older node gives. `refusal`: why the peer did not take it, in its own word. */
Json data_of(const Json& known, const std::string& refusal = {}) {
    Json out = Json::object();
    for (const char* name : {"id", "target", "action", "source"}) out[name] = known.contains(name) ? known[name] : Json(nullptr);
    out["gitHash"] = nullptr;
    if (!refusal.empty()) out["refusal"] = refusal;
    return out;
}

/** The two units of a request, and what the peer's own steps look like below the second. */
class Units {
public:
    Units(chain::ServiceChains& chains, portus::ChainKey key, const Request& asked) : chains_(chains), key_(std::move(key)) {
        change([&](ChainTree& tree, std::int64_t now_ms) {
            (void)tree.start(key_.call, now_ms);
            (void)tree.set_data(value_of(data_of(shown_of(asked))), now_ms);
            approve_ = tree.add(key_.call, {.name = "approve", .start = true}, now_ms).unit;
        });
    }

    void approved() {
        change([&](ChainTree& tree, std::int64_t now_ms) { (void)tree.finish(approve_, now_ms, UnitEffect::none); });
    }
    void not_approved(const std::string& reason) {
        // An answer that was no yes is final; none is not.
        const bool away = reason == federation::AuthorityUnavailable().what() || reason.starts_with("fetch failed") || reason.starts_with("The operation was aborted");
        change([&](ChainTree& tree, std::int64_t now_ms) {
            (void)tree.fail(approve_, {away ? "authority-unavailable" : "refused", away, {}}, UnitEffect::none, now_ms);
            (void)tree.finish(key_.call, now_ms, UnitEffect::none);
        });
    }

    /** `remote` as a request to another service: its rows are the other's. Empty when there is no room for it. */
    std::string call(const std::string& service, const std::string& operation, const Json& shown) {
        change([&](ChainTree& tree, std::int64_t now_ms) {
            portus::UnitSpec spec{.name = "remote", .after = approve_, .start = true};
            spec.req = portus::UnitRequest{service, operation, value_of(shown)};
            spec.call_unit_limit = tree.units_left();
            remote_ = tree.add(key_.call, spec, now_ms).unit;
            // Whatever comes of it, nothing more is done here.
            (void)tree.finish(key_.call, now_ms, UnitEffect::none);
        });
        return remote_;
    }
    /** `remote` as work of this chain, whose steps are read. */
    void begin_remote() {
        change([&](ChainTree& tree, std::int64_t now_ms) { remote_ = tree.add(key_.call, {.name = "remote", .after = approve_, .start = true}, now_ms).unit; });
    }

    void change(const std::function<void(ChainTree&, std::int64_t now_ms)>& work) { chains_.change(key_, work); }
    /** The peer said no; the sender then ends `remote`. */
    void refused(const Request& asked, const std::string& reason) {
        change([&](ChainTree& tree, std::int64_t now_ms) { (void)tree.set_data(value_of(data_of(shown_of(asked), reason)), now_ms); });
    }
    void fail_remote(portus::ChainProblem problem, UnitEffect effect) {
        change([&](ChainTree& tree, std::int64_t now_ms) {
            (void)tree.fail(remote_, std::move(problem), effect, now_ms);
            (void)tree.finish(key_.call, now_ms, effect);
        });
    }

    /** The steps that came since the last look. An older node says how each went once it is over. */
    void add_steps(const Json& steps) {
        change([&](ChainTree& tree, std::int64_t now_ms) {
            for (; seen_ < steps.size() && tree.units_left() > 0; ++seen_) {
                std::string name = fields::text_or_empty(steps[seen_], "step");
                std::ranges::replace(name, '_', '-');
                const auto added = tree.add(remote_, {.name = name, .required = false, .start = true}, now_ms);
                if (added.change != portus::ChainChange::ok) continue;
                if (fields::is_true(steps[seen_], "ok")) (void)tree.finish(added.unit, now_ms);
                else (void)tree.fail(added.unit, {"failed", false, {}}, UnitEffect::unknown, now_ms);
            }
        });
    }
    void remote_done(const Json& data) {
        change([&](ChainTree& tree, std::int64_t now_ms) {
            (void)tree.set_data(value_of(data), now_ms);
            (void)tree.set_result(remote_, value_of(data));
            (void)tree.finish(remote_, now_ms, UnitEffect::committed);
            (void)tree.finish(key_.call, now_ms, UnitEffect::none);
        });
    }

    [[nodiscard]] const std::string& remote() const { return remote_; }

private:
    chain::ServiceChains& chains_;
    const portus::ChainKey key_;
    std::string approve_;
    std::string remote_;
    std::size_t seen_ = 0;
};

/** False: `longest` went by first. */
bool wait(const std::function<bool()>& over, std::chrono::milliseconds longest) {
    constexpr std::chrono::milliseconds kStep{50};
    const auto until = std::chrono::steady_clock::now() + longest;
    while (!over()) {
        if (std::chrono::steady_clock::now() >= until) return false;
        std::this_thread::sleep_for(std::min(kStep, longest));
    }
    return true;
}

} // namespace

Request with_bootstrap(Request request, const Json& catalog) {
    if (request.bootstrap || (request.action != "update" && request.action != "deploy") || request.target.self) return request;
    const Json* service = backend::find_service(catalog, request.target.code);
    const std::string repository = service == nullptr ? "" : fields::text_or_empty(*service, "repo");
    if (is_bootstrap_repository(repository)) request.bootstrap = Json{{"repository", repository}, {"start", request.action == "deploy"}};
    return request;
}

portus::ChainOperation peer_operation_declaration() {
    portus::ChainOperation out;
    out.operation = kRecorded;
    out.root_name = "peer-operation";
    // The longest one there is at the peer, and a minute for the way.
    out.timeout_ms = chain_timeout_ms_of("deploy") + 60'000;
    out.retain_ms = kRetainMs;
    out.durable = true;
    out.required_units = kOwnUnits;
    out.required_depth = 2;
    return out;
}

PeerCallResult send_operation(const MeshClient& client, Approvals& approvals, const PeerRequest& request, long long now_ms, const std::function<void()>& authorized) {
    const auto send = [&](const Request& sent) {
        const Scope scope = scope_of(sent.target, sent.action);
        MeshClient::Call call;
        call.method = "POST";
        call.path = kOperations;
        call.action = scope.action;
        call.resource = scope.resource;
        call.body = lapilli::json::stringify(sent.json());
        call.timeout = std::chrono::seconds(15);
        call.authorized = authorized;
        auto answer = client.call(request.peer, call);
        const Json* operation = fields::member(answer.data, "operation");
        const auto id = operation == nullptr ? std::nullopt : fields::text(*operation, "id");
        // The administrator asked for exactly this: the peer may ask for a new token for it later.
        if (answer.ok && id) approvals.record(request.peer.id, {*id, scope, lapilli::crypto::sha256_hex(call.body)}, now_ms);
        return answer;
    };
    auto answer = send(request.offered);
    // A node from before that addition refuses it: once more as it was asked.
    if (request.offered.bootstrap && !request.asked.bootstrap && !answer.ok && answer.status == 400) answer = send(request.asked);
    return answer;
}

PeerCallResult read_operation(const MeshClient& client, const federation::RemotePeer& peer, const std::string& id) {
    MeshClient::Call call;
    call.path = std::string(kOperations) + "/" + lapilli::url::encode_uri_component(id);
    return client.call(peer, call);
}

std::optional<chain::ServiceChains::Run> PeerOperations::run(PeerRequest request) {
    auto lease = places_.take(request.peer.id);
    if (!lease) return std::nullopt;
    return [this, request = std::move(request), lease = std::move(lease)](const portus::ChainKey& key) {
        work_.start([this, request, key, lease](const std::atomic<bool>& stopping) { work(key, request, lease, stopping); });
    };
}

void PeerOperations::stop() {
    std::map<std::pair<std::string, std::string>, std::shared_ptr<celeritas::ChainClient>> clients;
    {
        std::lock_guard lock(mutex_);
        stopped_ = true;
        clients.swap(clients_);
    }
    for (const auto& [address, client] : clients) client->stop();
    work_.stop();
}

std::shared_ptr<celeritas::ChainClient> PeerOperations::client_of(const federation::PeerLink& link) {
    const auto peer = deps_.peer ? deps_.peer(link) : std::nullopt;
    std::lock_guard lock(mutex_);
    if (!peer || stopped_) return nullptr;
    auto& client = clients_[{link.service, link.url}];
    if (!client) client = std::make_shared<celeritas::ChainClient>(*peer);
    return client;
}

void PeerOperations::work(const portus::ChainKey& key, const PeerRequest& request, const chain::Places::Lease& lease, const std::atomic<bool>& stopping) {
    federation::MeshPolicy policy;
    try {
        policy = federation::read_mesh_policy(*deps_.env);
    } catch (const std::exception&) {
        // Said by the first request, as for one over HTTPS.
    }
    const auto* peer = policy.config ? policy.config->peer(request.peer.id) : nullptr;
    if (peer != nullptr && peer->link) over_link(key, request, *policy.config, *peer, lease, stopping);
    else over_https(key, request, stopping);
}

void PeerOperations::over_link(const portus::ChainKey& key, const PeerRequest& request, const federation::MeshConfig& config, const federation::PeerPolicy& policy,
                               const chain::Places::Lease& lease, const std::atomic<bool>& stopping) {
    const auto units = std::make_shared<Units>(*deps_.chains, key, request.offered);
    const Scope scope = scope_of(request.offered.target, request.offered.action);
    std::string grant;
    try {
        grant = deps_.client->issue_token(config, policy.subject, scope.action, scope.resource);
    } catch (const std::exception& error) {
        return units->not_approved(error.what());
    }
    units->approved();
    const std::string unit = units->call(policy.link->service, "site.operation.request", shown_of(request.offered));
    const auto context = unit.empty() ? std::nullopt : deps_.chains->child_context(key, unit);
    const auto client = client_of(*policy.link);
    if (!context || !client) return units->fail_remote({"unreachable", true, {}}, UnitEffect::none);

    const Json body = request.offered.json();
    // Before it is sent: the peer may ask again as soon as it has it.
    deps_.approvals->record(request.peer.id, {site_approval_of(context->chain, context->call), scope, site_digest_of(body)}, deps_.now_ms());
    celeritas::ChainRequest sent;
    sent.operation = chain::kSiteOperationRequest;
    sent.contract_version = chain::kOwnContractVersion;
    sent.params = portus::Json::object({{"grant", grant}, {"request", value_of(body)}});
    sent.context = *context;
    sent.timing.timeout_ms = chain_timeout_ms_of(request.offered.action);
    sent.durable = true;
    sent.retain_ms = kRetainMs;
    sent.credentials = [this, service = policy.link->service](std::uint16_t) { return celeritas::ChainCredentials{.service_auth = deps_.credential(service)}; };
    const auto heard = std::make_shared<std::atomic<bool>>(false);
    celeritas::ChainEvents events;
    events.advanced = [units, unit, heard](const portus::ChainCall&, const portus::ChainEnvelope& envelope) {
        units->change([&](ChainTree& tree, std::int64_t now_ms) {
            // First: the root may end with the row that comes with it.
            if (envelope.data) (void)tree.set_data(*envelope.data, now_ms);
            (void)tree.observe(unit, envelope, {}, now_ms);
        });
        *heard = true;
    };
    events.ended = [units, unit, heard, lease, asked = request.offered](const portus::ChainCall&, celeritas::ChainEnd end, const std::optional<celeritas::Refused>& refused) {
        *heard = true;
        if (end == celeritas::ChainEnd::Finished) return;
        if (refused) units->refused(asked, chain::reason_of(*refused));
        units->change([&](ChainTree& tree, std::int64_t now_ms) {
            if (end == celeritas::ChainEnd::Refused && refused) (void)tree.refuse(unit, refused->code, refused->retryable, now_ms);
            else (void)tree.fail(unit, {"unreachable", end == celeritas::ChainEnd::NotSent, {}}, end == celeritas::ChainEnd::Unknown ? UnitEffect::unknown : UnitEffect::none, now_ms);
        });
    };
    const auto id = client->start(std::move(sent), std::move(events));
    if (wait([&] { return stopping || *heard; }, deps_.first_answer)) return;
    client->forget(id);
    units->fail_remote({"unreachable", false, {}}, UnitEffect::unknown);
}

void PeerOperations::over_https(const portus::ChainKey& key, const PeerRequest& request, const std::atomic<bool>& stopping) {
    Units units(*deps_.chains, key, request.offered);
    bool authorized = false;
    const auto taken = send_operation(*deps_.client, *deps_.approvals, request, deps_.now_ms(), [&] {
        if (authorized) return;
        authorized = true;
        units.approved();
        units.begin_remote();
    });
    if (!authorized) return units.not_approved(taken.error.value_or(""));
    const Json* operation = fields::member(taken.data, "operation");
    const std::string id = operation == nullptr ? std::string() : fields::text_or_empty(*operation, "id");
    if (!taken.ok && taken.status && *taken.status < 500) {
        units.refused(request.offered, fields::text_or_empty(taken.data, "error"));
        return units.fail_remote({"refused", false, {}}, UnitEffect::none);
    }
    if (!taken.ok || id.empty()) return units.fail_remote({"unreachable", false, {}}, UnitEffect::unknown);

    long long heard = deps_.now_ms();
    for (;;) {
        if (wait([&] { return stopping.load(); }, deps_.poll)) return;
        const auto seen = read_operation(*deps_.client, request.peer, id);
        const Json* now = fields::member(seen.data, "operation");
        if (!seen.ok || now == nullptr) {
            const bool gone = seen.status == 404;
            if (gone || deps_.now_ms() - heard > deps_.silence.count()) return units.fail_remote({gone ? "interrupted" : "unreachable", false, {}}, UnitEffect::unknown);
            continue;
        }
        heard = deps_.now_ms();
        if (const Json* steps = fields::member(*now, "steps"); steps != nullptr && steps->is_array()) units.add_steps(*steps);
        const std::string status = fields::text_or_empty(*now, "status");
        if (status == "succeeded") return units.remote_done(data_of(*now));
        if (status == "failed") return units.fail_remote({"failed", false, {}}, UnitEffect::unknown);
    }
}

} // namespace excubitor::operations
