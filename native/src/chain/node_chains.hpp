// Domain: service-chain
// @spec サービスの作業チェーン / サービスへの運び方
// Chains over Celeritas (AIFormat protocol/service-transport.md): each request of a connected service has a number of its own
// for ServiceChains, and is where its answer and its pushes go. celeritas::ChainService is not used: this service has one
// ledger for the screens and the services, which begins a chain only once it is saved and only while the ledger is its own.
#pragma once

#include "chain/service_chains.hpp"

#include <celeritas/operation.hpp>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace excubitor::chain {

/** An error frame for a chain's own refusal. */
celeritas::Refusal chain_refusal_frame(portus::ChainError error);

/** Thread-safety: thread-safe, except use() (once, before the first request) and shut(). Reentrancy: ServiceChains, `dress` and the replies are called without the lock held. */
class NodeChains {
public:
    /** Puts what the operation's contract wants into `data`. `root`: the chain's own row as it was sent last, null before the first. Called from the thread of ServiceChains. */
    using Dress = std::function<void(const portus::ChainKey& key, portus::ChainEnvelope& envelope, const portus::ChainUnit* root)>;
    /** Asks ServiceChains; returns the refusal, if any. */
    using Ask = std::function<std::optional<celeritas::Refusal>(const portus::ChainDestination&)>;
    using Log = std::function<void(int level, const std::string& message, const lapilli::Json& fields)>;

    NodeChains(Dress dress, Log log);
    ~NodeChains();
    NodeChains(const NodeChains&) = delete;
    NodeChains& operator=(const NodeChains&) = delete;

    void use(ServiceChains& chains);
    /** For ServiceChainsDeps. False: the frame is for a screen. */
    bool send(const portus::ChainOutgoing& frame);
    void release(const portus::ChainDestination& to);

    /** `root`: what the caller has seen of the chain's own row, when the answer may leave it out. */
    void ask(const portus::ChainKey& key, const celeritas::Reply& reply, std::optional<portus::ChainUnit> root, const Ask& ask);
    /** After the node and ServiceChains stopped: lets go of the replies. */
    void shut();

private:
    struct State;
    std::shared_ptr<State> state_;
};

} // namespace excubitor::chain
