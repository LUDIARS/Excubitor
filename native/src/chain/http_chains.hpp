// Domain: service-chain
// @spec サービスの作業チェーン / 画面への運び方
// Chains over HTTPS (AIFormat protocol/chain-carriage.md 「画面: HTTPS」): each request waits here for its one answer, which
// ServiceChains sends from its own thread, and is never where a push goes. The body, the route and the browser guard are the
// caller's.
#pragma once

#include "chain/service_chains.hpp"

#include <portus/chain_json.hpp>

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::chain {

/** Thread-safety: thread-safe, except use() (once, before the first request). Reentrancy: calls ServiceChains without the lock held. */
class HttpChains {
public:
    /** The operation, its rights and `params` were checked. */
    struct Start {
        std::uint16_t operation = 0;
        std::uint16_t contract_version = 1;
        portus::ChainContext context;
        std::string digest;
        ServiceChains::Run run;
        /**
         * Whose chain it is when not a screen's: someone who showed a credential of their own. No screen reads such a chain
         * (GET /api/chains); the same request again gives what became of it.
         */
        std::string caller = {};
    };

    /** For ServiceChainsDeps. */
    void send(const portus::ChainOutgoing& frame);
    void use(ServiceChains& chains) { chains_ = &chains; }

    [[nodiscard]] portus::ChainHttpAnswer start(Start request);
    /** The chain was taken before and is still kept, whatever it was asked for. */
    [[nodiscard]] bool known(const portus::ChainContext& context, const std::string& caller = {}) const;
    /** GET /api/chains/{chain}/{call}. `query` is not decoded. */
    [[nodiscard]] portus::ChainHttpAnswer read(const std::string& chain, const std::string& call, const std::string& query);
    /** POST /api/chains/{chain}/{call}/cancel */
    [[nodiscard]] portus::ChainHttpAnswer cancel(const std::string& chain, const std::string& call, const std::string& body);

private:
    /** Asks with a connection of its own and waits for the answer. `ask` returns the refusal, if any. */
    portus::ChainHttpAnswer exchange(std::chrono::milliseconds longest, const std::function<std::optional<portus::ChainError>(const portus::ChainDestination&)>& ask);

    ServiceChains* chains_ = nullptr;
    std::mutex mutex_;
    std::condition_variable answered_;
    std::uint64_t last_connection_ = 0;
    /** The requests that wait; the answer once it is there. */
    std::map<std::uint64_t, std::optional<portus::ChainOutgoing>> waiting_;
};

} // namespace excubitor::chain
