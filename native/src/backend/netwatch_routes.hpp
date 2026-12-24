// Domain: http-api
// The API of the traffic watch, the blocks and the DNS filter (src/netwatch/router.ts, block-router.ts,
// src/dnsfilter/router.ts):
//   GET    /api/v1/netwatch/status, /api/v1/netwatch/destinations
//   GET    /api/v1/netwatch/blocks, POST the same, DELETE /api/v1/netwatch/blocks/:id
//   GET    /api/v1/dns-filter/status, /api/v1/dns-filter/queries
//   GET    /api/v1/dns-filter/rules, POST the same, DELETE /api/v1/dns-filter/rules/:id
// Reading answers from memory: no capture, look-up or file on a request.
#pragma once

#include "backend/api_router.hpp"
#include "dnsfilter/dns_filter.hpp"
#include "netwatch/blocks.hpp"
#include "netwatch/list_view.hpp"

#include <functional>

namespace excubitor::backend {

void add_netwatch_routes(ApiRouter& router, std::function<netwatch::NetwatchSnapshot()> snapshot, netwatch::Blocks& blocks);
void add_dns_filter_routes(ApiRouter& router, dnsfilter::DnsFilter& filter);

} // namespace excubitor::backend
