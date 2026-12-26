// Domain: federation
// @spec Revisor の OS 別ビルド依頼
// revisor-build.dispatch as a chain, for Concordia over the connection between services (spec/interface/operations.md): the
// request Revisor left in the exchange folder is sent once, followed until the peer has built it, and handed to Revisor.
#pragma once

#include "chain/chain_work.hpp"
#include "chain/own_contract.hpp"
#include "chain/places.hpp"
#include "revisor_build/dispatch.hpp"

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace excubitor::revisor_build {

struct DispatchChainsDeps {
    chain::ServiceChains* chains = nullptr;
    chain::NodeChains* carriage = nullptr;
    /** Where Revisor and its folder are, for a request; nullopt: not set up here. */
    std::function<std::optional<DispatchInput>(const std::string& request_id)> input;
    DispatchDeps builds;
    /** The service may use this operation at all. */
    std::function<bool(const std::string& service)> permitted;
    std::function<void(int level, const std::string& message, const Json& fields)> log;
    /** Between two questions to the peer. */
    std::chrono::milliseconds look_every{5'000};
    /** How long the peer may say nothing. */
    std::chrono::milliseconds silence{300'000};
};

/** For ServiceChains. */
portus::ChainOperation dispatch_chain_declaration();

/** Thread-safety: thread-safe, except stop() and the destructor, which are the owner's. Reentrancy: DispatchChainsDeps is called without a lock held. */
class DispatchChains {
public:
    explicit DispatchChains(DispatchChainsDeps deps) : deps_(std::move(deps)) {}

    /** For ServiceNode::open. This object is used until the node stopped. */
    [[nodiscard]] celeritas::Operation operation();
    /** After the node. The build goes on; its chain ends as `interrupted` after the next start. */
    void stop() { work_.stop(); }

private:
    void dispatch(const celeritas::Request& request, const celeritas::Reply& reply);
    void follow(const portus::ChainKey& key, const DispatchInput& input, std::int64_t until_ms, const std::atomic<bool>& stopping) const;

    const DispatchChainsDeps deps_;
    /** By request. */
    const chain::Places places_{1};
    chain::ChainWork work_;
};

} // namespace excubitor::revisor_build
