// Domain: federation
// @spec 拠点メッシュ / 拠点どうしの接続
// What another site's Excubitor asks over the connection between services (spec/interface/service-link.md, contract 0x0d):
//   site.operation.request   an operation here, as a chain, with Cernere's token for exactly that action and target
//   site.grant.renew         a new token for a request of ours that waited there longer than the first one lives
// Who a connected service is, and what it may, comes from the administrator's file and from Cernere, as over HTTPS.
#pragma once

#include "chain/chain_work.hpp"
#include "chain/own_contract.hpp"
#include "chain/places.hpp"
#include "federation/inbound_auth.hpp"
#include "operations/operation_chains.hpp"
#include "operations/reauthorize.hpp"

#include <celeritas/operation.hpp>

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace excubitor::operations {

/** What identifies a request between two sites: the asking side's name for the chain. */
std::string site_approval_of(const std::string& chain, const std::string& call);
/** What stays the same when a request is sent again: `request` without the token of Concordia's site, which is written nowhere. */
std::string site_digest_of(const Json& request);

struct SiteOperationsDeps {
    chain::ServiceChains* chains = nullptr;
    chain::NodeChains* carriage = nullptr;
    OperationChains* operations = nullptr;
    AcceptDeps accept;
    std::function<std::shared_ptr<const Json>()> catalog;
    ReauthorizeDeps permissions;
    Approvals* approvals = nullptr;
    /** ServiceNode::is_key_of */
    federation::InboundAuth::KeyCheck is_key_of;
    std::function<long long()> now_ms;
};

/** Thread-safety: thread-safe, except stop() and the destructor, which are the owner's. Reentrancy: none needed. */
class SiteOperations {
public:
    explicit SiteOperations(SiteOperationsDeps deps) : deps_(std::move(deps)) {}

    /** For ServiceNode::open. */
    [[nodiscard]] std::vector<celeritas::Operation> operations();

    /** After the node. */
    void stop() { work_.stop(); }

private:
    /** Cernere and git are asked in it: neither may hold up the connection. */
    celeritas::Operation aside(std::uint16_t number, void (SiteOperations::*work)(const celeritas::Request&, const celeritas::Reply&) const);
    void request(const celeritas::Request& request, const celeritas::Reply& reply) const;
    void renew(const celeritas::Request& request, const celeritas::Reply& reply) const;

    const SiteOperationsDeps deps_;
    /** By service. */
    const chain::Places places_{4};
    chain::ChainWork work_;
};

/** ReauthorizeDeps::renew: asks the site that sent the request, and checks what it gives. `call`: ServiceNode::call to that site. */
Denial renew_over_link(const federation::PeerLink& peer, const ApprovedScope& approved, federation::InboundAuth& auth, const federation::InboundAuth::KeyCheck& is_key_of,
                       const std::function<celeritas::Answer(const portus::Json& params, std::chrono::milliseconds wait)>& call, const std::function<long long()>& now_ms);

} // namespace excubitor::operations
