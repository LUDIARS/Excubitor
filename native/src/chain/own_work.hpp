// Domain: service-chain
// The requests of the own contract (chain/own_contract.hpp) that have to ask someone else first (Cernere, git, a disk): each on a
// thread of its own, so that none holds up the connection, and a few at once for each caller.
#pragma once

#include "chain/chain_work.hpp"
#include "chain/own_contract.hpp"
#include "chain/places.hpp"

#include <celeritas/operation.hpp>

#include <cstdint>
#include <functional>

namespace excubitor::chain {

/** Thread-safety: thread-safe, except stop() and the destructor, which are the owner's. Reentrancy: the work is called without a lock held. */
class OwnWork {
public:
    /** `work` answers through the reply; what it throws is said to be `unavailable`. */
    celeritas::Operation operation(std::uint16_t number, std::function<void(const celeritas::Request&, const celeritas::Reply&)> work);
    /** After the node: waits for the work under way. */
    void stop() { work_.stop(); }

private:
    /** By service. */
    const Places places_{4};
    ChainWork work_;
};

} // namespace excubitor::chain
