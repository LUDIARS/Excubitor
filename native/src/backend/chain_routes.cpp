// Domain: http-api
#include "backend/chain_routes.hpp"

#include <utility>

namespace excubitor::backend {

LocalResponse chain_response(portus::ChainHttpAnswer answer) {
    LocalResponse response;
    response.status = answer.status;
    response.body = std::move(answer.body);
    return response;
}

void add_chain_routes(ApiRouter& router, chain::HttpChains& chains) {
    router.add("GET", "/api/chains/:chain/:call", [&chains](const ApiRequest& request) {
        return chain_response(chains.read(request.param("chain"), request.param("call"), request.http.query));
    });
    router.add("POST", "/api/chains/:chain/:call/cancel", [&chains](const ApiRequest& request) {
        return chain_response(chains.cancel(request.param("chain"), request.param("call"), request.http.body));
    });
}

} // namespace excubitor::backend
