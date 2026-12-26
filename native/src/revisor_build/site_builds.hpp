// Domain: federation
// @spec Revisor の OS 別ビルド依頼
// The site that builds, over the connection between services (spec/interface/service-link.md):
//   site.build.request   fetches the files from the site that asks, and builds as a chain
//   site.build.read      what became of it, with the log as a file to fetch
#pragma once

#include "chain/held_files.hpp"
#include "chain/own_work.hpp"
#include "federation/inbound_auth.hpp"
#include "operations/operation_chains.hpp"
#include "operations/site_client.hpp"
#include "revisor_build/receive.hpp"

#include <functional>
#include <vector>

namespace excubitor::revisor_build {

struct SiteBuildsDeps {
    chain::ServiceChains* chains = nullptr;
    chain::NodeChains* carriage = nullptr;
    chain::HeldFiles* files = nullptr;
    operations::OperationChains* operations = nullptr;
    const operations::SiteClient* client = nullptr;
    federation::InboundAuth* auth = nullptr;
    /** ServiceNode::is_key_of */
    federation::InboundAuth::KeyCheck is_key_of;
    ReceiveDeps receive;
};

/** Thread-safety: thread-safe. Reentrancy: none needed. */
class SiteBuilds {
public:
    explicit SiteBuilds(SiteBuildsDeps deps) : deps_(std::move(deps)) {}

    /** For ServiceNode::open. This object is used until `work` stopped. */
    [[nodiscard]] std::vector<celeritas::Operation> operations(chain::OwnWork& work);

private:
    void request(const celeritas::Request& request, const celeritas::Reply& reply) const;
    void read(const celeritas::Request& request, const celeritas::Reply& reply) const;
    /** The body the asking site holds for us. Throws std::runtime_error. */
    [[nodiscard]] std::string payload_of(const std::string& peer_id, const chain::FileNote& note) const;

    const SiteBuildsDeps deps_;
};

} // namespace excubitor::revisor_build
