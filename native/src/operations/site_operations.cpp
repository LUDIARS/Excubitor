// Domain: federation
#include "operations/site_operations.hpp"

#include "common/body_reader.hpp"
#include "common/json_fields.hpp"

#include <portus/cbor.hpp>

#include <utility>

namespace excubitor::operations {
namespace {

using chain::OwnError;
using federation::Caller;
using federation::Refusal;

/** Cernere is asked for five seconds at most, and the way there and back takes some. */
constexpr std::chrono::seconds kRenewWait{12};

Json as_json(const portus::Json& value) { return lapilli::json::parse(value.dump()); }
portus::Json as_params(const Json& value) { return portus::Json::parse(lapilli::json::stringify(value)); }

void refuse(const celeritas::Reply& reply, OwnError error, const std::string& message = {}) { (void)reply.refuse(chain::own_refusal(error, message)); }
void refuse(const celeritas::Reply& reply, const Refusal& refusal) {
    const bool later = refusal.error == "authority_unavailable";
    (void)reply.refuse(chain::own_refusal(refusal.status == 503 ? OwnError::unavailable : OwnError::forbidden, refusal.error, later));
}
void refuse(const celeritas::Reply& reply, const Rejection& rejection) {
    const bool later = may_try_later(rejection);
    const bool busy = rejection.error == "operation_busy" || rejection.error == "daily_update_active";
    (void)reply.refuse(chain::own_refusal(busy ? OwnError::busy : rejection.status == 400 ? OwnError::invalid_argument : OwnError::rejected, rejection.error, later));
}

} // namespace

std::string site_approval_of(const std::string& chain, const std::string& call) { return "chain:" + chain + ":" + call; }

std::string site_digest_of(const Json& request) {
    Json told = request;
    if (told.contains("federation_site") && told["federation_site"].is_object()) told["federation_site"].erase("token");
    return portus::chain_request_digest(chain::kSiteOperationRequest, chain::kOwnContractVersion, as_params(told));
}

std::vector<celeritas::Operation> SiteOperations::operations() {
    return {aside(chain::kSiteOperationRequest, &SiteOperations::request), aside(chain::kSiteGrantRenew, &SiteOperations::renew)};
}

celeritas::Operation SiteOperations::aside(std::uint16_t number, void (SiteOperations::*work)(const celeritas::Request&, const celeritas::Reply&) const) {
    return chain::own_operation(number, [this, work](celeritas::Request&& asked, const celeritas::Reply& reply) {
        auto lease = places_.take(asked.caller.service);
        if (!lease) return refuse(reply, OwnError::busy);
        work_.start([this, work, asked = std::make_shared<celeritas::Request>(std::move(asked)), reply, lease = std::move(lease)](const std::atomic<bool>&) {
            try {
                (this->*work)(*asked, reply);
            } catch (const std::exception&) {
                refuse(reply, OwnError::unavailable);
            }
        });
    });
}

void SiteOperations::request(const celeritas::Request& request, const celeritas::Reply& reply) const {
    for (const auto& [name, value] : request.params.members()) {
        if (name != "ctx" && name != "grant" && name != "request") return refuse(reply, OwnError::invalid_argument, name + " is not a part of this request");
    }
    const auto* ctx = request.params.find("ctx");
    const auto* grant = request.params.find("grant");
    const auto* wanted = request.params.find("request");
    const auto context = portus::parse_chain_context(ctx != nullptr ? *ctx : portus::Json());
    if (!context.value) return refuse(reply, OwnError::invalid_argument, context.problem);
    if (grant == nullptr || !grant->is_string() || wanted == nullptr || !wanted->is_object()) return refuse(reply, OwnError::invalid_argument, "grant and request are needed");

    const Json body = as_json(*wanted);
    const auto parsed = parse_request(body);
    const auto* given = std::get_if<Request>(&parsed);
    const auto number = given == nullptr ? std::uint16_t{0} : chain_operation_of(given->action);
    if (number == 0 || given->action == kServiceUpdateAction) return refuse(reply, OwnError::invalid_argument, "request is not one this operation takes");
    const std::string& site = request.caller.service;
    const std::string digest = site_digest_of(body);
    chain::OwnStart start{number, 1, *context.value, digest, {}};
    // One that is there already is only read; whatever became of the rest, it does not run again.
    if (!deps_.chains->known({site, context.value->chain, context.value->call})) {
        const auto admitted = deps_.permissions.auth->linked(site, grant->as_string(), deps_.is_key_of);
        if (const auto* refused = std::get_if<Refusal>(&admitted)) return refuse(reply, *refused);
        const auto& caller = std::get<Caller>(admitted);
        const Scope scope = scope_of(given->target, given->action);
        if (!caller.permits(scope.action, scope.resource, deps_.now_ms())) return refuse(reply, Refusal{403, "operation_grant_required"});
        Requester requester;
        requester.requested_by = caller.subject.value_or(caller.peer_name);
        requester.peer_id = caller.peer_id;
        requester.request_digest = digest;
        requester.approval = site_approval_of(context.value->chain, context.value->call);
        requester.expires_at = caller.expires_at;
        requester.authorize = [again = caller.reauthorize, scope, now_ms = deps_.now_ms] { return again().permits(scope.action, scope.resource, now_ms()); };
        auto prepared = prepare(body, *deps_.catalog(), requester, deps_.accept);
        if (const auto* rejected = std::get_if<Rejection>(&prepared)) return refuse(reply, *rejected);
        if (const auto busy = deps_.operations->busy(std::get<Prepared>(prepared))) return refuse(reply, *busy);
        start.run = deps_.operations->run(std::move(std::get<Prepared>(prepared)), std::move(requester));
    } else {
        start.run = [](const portus::ChainKey&) {};
    }
    chain::start_chain(*deps_.chains, *deps_.carriage, site, reply, std::move(start));
}

void SiteOperations::renew(const celeritas::Request& request, const celeritas::Reply& reply) const {
    const auto asked = parse_reauthorization(as_json(request.params));
    if (!asked) return refuse(reply, OwnError::invalid_argument);
    std::string grant;
    try {
        const auto config = federation::read_mesh_config(*deps_.permissions.env);
        const auto id = config.linked_peer(request.caller.service);
        const auto peer = id ? deps_.permissions.peers->get(*id) : std::nullopt;
        if (!peer || !peer->enabled) return refuse(reply, Refusal{403, "peer_not_registered"});
        // Only what our own administrator sent there, once.
        if (!deps_.approvals->take(*id, *asked, deps_.now_ms())) return refuse(reply, Refusal{403, "approval_not_found"});
        grant = deps_.permissions.client->issue_token(config, config.peer(*id)->subject, asked->scope.action, asked->scope.resource);
    } catch (const std::exception&) {
        return refuse(reply, Refusal{503, "authority_unavailable"});  // nothing else stands in for Cernere
    }
    (void)reply.finish(portus::cbor_encode(portus::Json::object({{"grant", grant}})).bytes.value());
}

Denial renew_over_link(const federation::PeerLink& peer, const ApprovedScope& approved, federation::InboundAuth& auth, const federation::InboundAuth::KeyCheck& is_key_of,
                       const std::function<celeritas::Answer(const portus::Json& params, std::chrono::milliseconds wait)>& call, const std::function<long long()>& now_ms) {
    const auto answer = call(portus::Json::object({{"operation_id", approved.operation_id}, {"action", approved.scope.action}, {"resource", approved.scope.resource}, {"request_digest", approved.request_digest}}), kRenewWait);
    if (answer.refused) {
        const std::string reason = chain::reason_of(*answer.refused);
        return (answer.refused->retryable ? "requester_unreachable: " : "requester_refused: ") + (reason.empty() ? std::to_string(answer.refused->code) : reason);
    }
    if (!answer.body) return "requester_unreachable: " + answer.reason;
    const auto* grant = answer.body->find("grant");
    if (grant == nullptr || !grant->is_string()) return "requester_response_invalid";
    const auto admitted = auth.linked(peer.service, grant->as_string(), is_key_of);
    if (const auto* refused = std::get_if<Refusal>(&admitted)) return "reauthorization_rejected: " + refused->error;
    return std::get<Caller>(admitted).permits(approved.scope.action, approved.scope.resource, now_ms()) ? Denial{} : Denial("operation_grant_revoked");
}

} // namespace excubitor::operations
