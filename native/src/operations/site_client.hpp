// Domain: federation
// @spec 拠点メッシュ / 拠点どうしの接続
// The asking side of what two sites give each other over the connection between services, for the peers whose entry in the
// administrator's file has a `link`: a repository's main branch, and a build of Revisor's with its files.
#pragma once

#include "chain/held_files.hpp"
#include "federation/mesh_client.hpp"

#include <celeritas/chain_client.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace excubitor::operations {

struct SiteClientDeps {
    const env::Reader* env = nullptr;
    const federation::MeshClient* client = nullptr;
    chain::HeldFiles* files = nullptr;
    /** ServiceNode::call, ServiceNode::chains_at and ServiceNode::credential. */
    std::function<celeritas::Answer(const federation::PeerLink&, std::uint16_t operation, const portus::Json& params, std::chrono::milliseconds wait)> call;
    std::function<std::shared_ptr<celeritas::ChainClient>(const federation::PeerLink&)> chains_at;
    std::function<std::string(const std::string& service)> credential;
    /** False: Excubitor stops, and no one waits any more. */
    std::function<bool()> running;
};

/** Thread-safety: thread-safe. Reentrancy: SiteClientDeps is called without a lock held. */
class SiteClient {
public:
    explicit SiteClient(SiteClientDeps deps) : deps_(std::move(deps)) {}

    /** Where the peer is; nullopt: it is asked over HTTPS. */
    [[nodiscard]] std::optional<federation::PeerLink> link_of(const std::string& peer_id) const;

    /** MeshClient::bundle over the link; nullopt: the peer has none. Waits for as long as git may take there. */
    [[nodiscard]] std::optional<federation::MeshClient::Download> bundle(const federation::RemotePeer& peer, const std::string& repository, const std::string& destination) const;

    /** The other side's file, written to `destination`. Throws std::runtime_error with the reason. */
    void fetch(const federation::PeerLink& link, const chain::FileNote& note, const std::string& grant, const std::string& destination) const;

    /** Revisor's build request (POST /api/v1/federation/operations/revisor-build) and what became of it; nullopt: the peer has no link. */
    [[nodiscard]] std::optional<federation::PeerCallResult> request_build(const federation::RemotePeer& peer, const std::string& operation_id, const std::string& body) const;
    [[nodiscard]] std::optional<federation::PeerCallResult> read_build(const federation::RemotePeer& peer, const std::string& operation_id) const;

private:
    struct Site {
        federation::MeshConfig config;
        std::string subject;
        federation::PeerLink link;
    };
    [[nodiscard]] std::optional<Site> site_of(const std::string& peer_id) const;
    /** Cernere's token for one thing. Throws. */
    [[nodiscard]] std::string grant(const Site& site, const std::string& action, const std::string& resource) const;
    /** Waits for the chain's end and gives its `data`. Throws std::runtime_error with the reason. */
    [[nodiscard]] portus::Json follow(const federation::PeerLink& link, celeritas::ChainRequest request) const;

    const SiteClientDeps deps_;
};

} // namespace excubitor::operations
