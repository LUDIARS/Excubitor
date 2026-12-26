// Domain: compute
// @spec 依頼と照会
// What Concordia asks of the site this Excubitor leads, over the connection between services (spec/interface/colab.md):
// colab.peer.job.submit as a chain that shows how far the job is until its runtime is given back, and the ones that ask the
// site once. The site is asked over the mesh as before, so an older one answers too.
#pragma once

#include "chain/chain_work.hpp"
#include "chain/held_files.hpp"
#include "chain/own_contract.hpp"
#include "chain/places.hpp"
#include "colab/protocol.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace excubitor::colab {

/** What the site said, once it was checked. */
struct PeerAnswer {
    /** 502 with "colab_site_response_unverified": nobody knows what it said. */
    int status = 0;
    /** A receipt, a manifest, one file's name, length and digest, or {"error"}. */
    Json value;
    /** The file. */
    std::string bytes = {};

    [[nodiscard]] bool ok() const { return status >= 200 && status < 300; }
};

struct PeerChainsDeps {
    chain::ServiceChains* chains = nullptr;
    chain::NodeChains* carriage = nullptr;
    chain::HeldFiles* files = nullptr;
    /** The site is the one this Excubitor leads, and its entry is not shut. */
    std::function<bool(const std::string& site)> registered;
    /** `action`: kSubmit, kStatus, kCancel or kCollect. `id` is empty for kSubmit. Does not throw. */
    std::function<PeerAnswer(const std::string& site, const char* action, const std::string& id, const Json& payload)> ask;
    /** The service may use these operations at all. */
    std::function<bool(const std::string& service)> permitted;
    std::function<std::int64_t()> now_ms;
    /** Between two looks at a job under way. */
    std::chrono::milliseconds look_every{5'000};
    /** How long a runtime that nobody saw go may take until the chain gives up on it. The site goes on looking. */
    std::chrono::milliseconds release_wait{60'000};
};

/** For ServiceChains. */
std::vector<portus::ChainOperation> peer_chain_declarations();

/** Thread-safety: thread-safe, except stop() and the destructor, which are the owner's. Reentrancy: PeerChainsDeps is called without a lock held. */
class PeerChains {
public:
    explicit PeerChains(PeerChainsDeps deps) : deps_(std::move(deps)) {}

    /** For ServiceNode::open. This object is used until the node stopped. */
    [[nodiscard]] std::vector<celeritas::Operation> operations();
    /** ServiceChainsDeps::stop_units, for any chain: the site is told to stop the job of this one. */
    void stop_units(const portus::ChainKey& key);
    /** After the node. The jobs go on; their chains end as `interrupted` after the next start. */
    void stop() { work_.stop(); }

private:
    using Flag = std::shared_ptr<std::atomic<bool>>;

    void submit(const celeritas::Request& request, const celeritas::Reply& reply);
    /** read, cancel and collect: one question. */
    void once(const char* action, const celeritas::Request& request, const celeritas::Reply& reply);
    /** What both begin with; nullopt: refused. */
    [[nodiscard]] std::optional<portus::ChainContext> begin(const celeritas::Request& request, const celeritas::Reply& reply) const;
    void follow(const portus::ChainKey& key, const std::string& site, const Json& job, std::int64_t until_ms, const std::atomic<bool>& stopping, const std::atomic<bool>& cancelled) const;
    void look(const portus::ChainKey& key, const std::string& site, const char* action, const std::string& id, const Json& payload) const;

    const PeerChainsDeps deps_;
    /** By site: the questions that are asked once. */
    const chain::Places places_{4};
    std::mutex mutex_;
    /** Set when the chain is to stop. */
    std::map<portus::ChainKey, Flag> cancels_;
    chain::ChainWork work_;
};

} // namespace excubitor::colab
