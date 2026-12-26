// Domain: http-api
// @spec サービスの作業チェーン / 画面への運び方
// Reading and cancelling a chain over HTTPS (AIFormat protocol/chain-carriage.md). The routes that start one belong to their areas.
//   GET  /api/chains/:chain/:call?afterSeq=
//   POST /api/chains/:chain/:call/cancel
#pragma once

#include "backend/api_router.hpp"
#include "chain/http_chains.hpp"

namespace excubitor::backend {

void add_chain_routes(ApiRouter& router, chain::HttpChains& chains);

/** An answer of the chain's own making. */
LocalResponse chain_response(portus::ChainHttpAnswer answer);
/** A request that made no chain. */
LocalResponse chain_refusal(int status, const std::string& code, const std::string& message, bool retryable = false);

} // namespace excubitor::backend
