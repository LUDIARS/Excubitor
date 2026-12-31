// Domain: service-chain
#include "chain/own_work.hpp"

#include <memory>
#include <utility>

namespace excubitor::chain {

celeritas::Operation OwnWork::operation(std::uint16_t number, std::function<void(const celeritas::Request&, const celeritas::Reply&)> work) {
    return own_operation(number, [this, work = std::move(work)](celeritas::Request&& asked, const celeritas::Reply& reply) {
        auto lease = places_.take(asked.caller.service);
        if (!lease) {
            (void)reply.refuse(own_refusal(OwnError::busy));
            return;
        }
        work_.start([work, asked = std::make_shared<const celeritas::Request>(std::move(asked)), reply, lease = std::move(lease)](const std::atomic<bool>&) {
            try {
                work(*asked, reply);
            } catch (const std::exception&) {
                (void)reply.refuse(own_refusal(OwnError::unavailable));
            }
        });
    });
}

} // namespace excubitor::chain
