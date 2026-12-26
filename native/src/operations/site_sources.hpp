// Domain: federation
// @spec 拠点メッシュ / 外部に出られない拠点の更新元
// The giving side of a repository's main branch over the connection between services (spec/interface/service-link.md):
//   site.bundle.create   makes the bundle, as a chain, for a site that may have it
//   site.file.read       a piece of it, or of any other file held for the caller
#pragma once

#include "chain/chain_work.hpp"
#include "chain/held_files.hpp"
#include "chain/own_work.hpp"
#include "chain/places.hpp"
#include "federation/inbound_auth.hpp"
#include "process/exec_capture.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace excubitor::operations {

using lapilli::Json;

/** git three times five minutes, and ten seconds for the rest. */
inline constexpr std::int64_t kBundleTimeoutMs = 910'000;

/** The operation as ServiceChains has it declared. */
portus::ChainOperation bundle_chain_declaration();

struct SiteSourcesDeps {
    chain::ServiceChains* chains = nullptr;
    chain::NodeChains* carriage = nullptr;
    chain::HeldFiles* files = nullptr;
    federation::InboundAuth* auth = nullptr;
    /** ServiceNode::is_key_of */
    federation::InboundAuth::KeyCheck is_key_of;
    std::function<std::shared_ptr<const Json>()> catalog;
    process::ExecCapture exec;
    std::function<long long()> now_ms;
};

/** Thread-safety: thread-safe, except stop() and the destructor, which are the owner's. Reentrancy: none needed. */
class SiteSources {
public:
    explicit SiteSources(SiteSourcesDeps deps) : deps_(std::move(deps)) {}

    /** For ServiceNode::open. This object is used until `work` stopped. */
    [[nodiscard]] std::vector<celeritas::Operation> operations(chain::OwnWork& work);
    /** After `work`. */
    void stop() { work_.stop(); }

private:
    void create(const celeritas::Request& request, const celeritas::Reply& reply);
    void read(const celeritas::Request& request, const celeritas::Reply& reply) const;
    void make(const portus::ChainKey& key, const std::string& repository) const;
    /** The reason the service may not have the repository; nothing when it may. */
    [[nodiscard]] std::optional<federation::Refusal> refused(const std::string& service, const std::string& grant, const std::string& repository) const;

    const SiteSourcesDeps deps_;
    /** By repository. */
    const chain::Places places_{1};
    chain::ChainWork work_;
};

} // namespace excubitor::operations
