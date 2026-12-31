// Domain: http-api
#pragma once

#include "backend/access_jwt.hpp"
#include "backend/http_relay.hpp"
#include <lapilli/http/client.hpp>

namespace excubitor::process { class PortReportCache; }
namespace excubitor::backend {

// Configuration is read at boot. No HTTP field can select a key server.
using RuntimeReader = std::function<lapilli::Json()>;
using KeyTransport = std::function<lapilli::http::ClientResponse(const lapilli::http::ClientRequest&)>;
AccessGuard public_access_guard(std::string_view origins, RuntimeReader runtime,
                                KeyTransport transport = lapilli::http::fetch,
                                AccessClock clock = std::chrono::steady_clock::now);

#ifdef EXCUBITOR_ISOLATED_PORT_READS
// Additional restriction for the isolated reader. The trusted owner must
// confirm the exact verified credential (SHA-256 hex) and target on each
// check. No production decision source or token format is implied.
using ListRestriction = std::function<bool(const AccessIdentity&, std::string_view, std::string_view)>;
RelayOptions isolated_admin_lists(std::string origin, RuntimeReader admin, KeyTransport transport,
                                  std::shared_ptr<const process::PortReportCache> ports,
                                  ListRestriction allowed, AccessClock clock = std::chrono::steady_clock::now);
#endif

// One application, one trusted target. No implicit role from an Access token.
// Intended for the isolated reader only. No runtime grants are configured.
struct LivenessGrant {
    std::string email;
    std::string subject;
    std::string service;
};
RelayOptions isolated_liveness_reader(std::string origin, RuntimeReader runtime,
                                      KeyTransport transport, std::string database,
                                      LivenessGrant grant);
} // namespace excubitor::backend
