// Domain: federation
// @spec 拠点メッシュ / 拠点どうしの接続
// operation.peer.request (spec/interface/operations.md): what the administrator asks another site for, as a chain here with the
// other site's units below it. Over the connection between services when the administrator's file gives the peer a `link`;
// otherwise over HTTPS as before, where the steps are read until the operation is over. One way never takes over from the
// other: a request may have arrived although its answer did not.
#pragma once

#include "chain/chain_work.hpp"
#include "chain/places.hpp"
#include "chain/service_chains.hpp"
#include "federation/mesh_client.hpp"
#include "operations/permits.hpp"
#include "operations/request.hpp"

#include <celeritas/chain_client.hpp>

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace excubitor::operations {

/** withBootstrapFallback: a peer that does not have the service yet can clone the repository this catalog names. */
Request with_bootstrap(Request request, const Json& catalog);

struct PeerOperationsDeps {
    chain::ServiceChains* chains = nullptr;
    const env::Reader* env = nullptr;
    const federation::MeshClient* client = nullptr;
    Approvals* approvals = nullptr;
    /** ServiceNode::peer; nullopt while the connection between services is not set up here. */
    std::function<std::optional<celeritas::Peer>(const federation::PeerLink&)> peer;
    /** ServiceNode::credential */
    std::function<std::string(const std::string& service)> credential;
    std::function<long long()> now_ms;
    /** How long a linked peer may take to say it has the request. Later, an operation would come as a surprise: it is not sent any more. */
    std::chrono::milliseconds first_answer{30'000};
    /** Between two looks at an operation of a peer without a link, and how long it may give no answer: it may be restarting. */
    std::chrono::milliseconds poll{3'000};
    std::chrono::milliseconds silence{1'200'000};
};

struct PeerRequest {
    federation::RemotePeer peer;
    Request asked;
    /** `asked` with what an older node may not know. */
    Request offered;
};

/** The operation as ServiceChains has it declared. */
portus::ChainOperation peer_operation_declaration();

/** Sends `offered`, or `asked` when the peer is from before the bootstrap; the peer may ask again for what it took. `authorized`: Cernere gave its permission. */
federation::PeerCallResult send_operation(const federation::MeshClient& client, Approvals& approvals, const PeerRequest& request, long long now_ms,
                                          const std::function<void()>& authorized = [] {});
/** GET /api/v1/federation/operations/:id at the peer. */
federation::PeerCallResult read_operation(const federation::MeshClient& client, const federation::RemotePeer& peer, const std::string& id);

/** Thread-safety: thread-safe, except stop() and the destructor, which are the owner's. Reentrancy: PeerOperationsDeps is called without the lock held. */
class PeerOperations {
public:
    explicit PeerOperations(PeerOperationsDeps deps) : deps_(std::move(deps)) {}
    ~PeerOperations() { stop(); }
    PeerOperations(const PeerOperations&) = delete;
    PeerOperations& operator=(const PeerOperations&) = delete;

    /** nullopt: four for this peer are under way. */
    [[nodiscard]] std::optional<chain::ServiceChains::Run> run(PeerRequest request);
    /** Before the node of the connection between services. The peers go on with what they took. */
    void stop();

private:
    void work(const portus::ChainKey& key, const PeerRequest& request, const chain::Places::Lease& lease, const std::atomic<bool>& stopping);
    void over_link(const portus::ChainKey& key, const PeerRequest& request, const federation::MeshConfig& config, const federation::PeerPolicy& policy, const chain::Places::Lease& lease,
                   const std::atomic<bool>& stopping);
    void over_https(const portus::ChainKey& key, const PeerRequest& request, const std::atomic<bool>& stopping);
    /** Null while there is no connection. */
    std::shared_ptr<celeritas::ChainClient> client_of(const federation::PeerLink& link);

    const PeerOperationsDeps deps_;
    const chain::Places places_{4};
    std::mutex mutex_;
    /** By service and address. */
    std::map<std::pair<std::string, std::string>, std::shared_ptr<celeritas::ChainClient>> clients_;
    bool stopped_ = false;
    chain::ChainWork work_;
};

} // namespace excubitor::operations
