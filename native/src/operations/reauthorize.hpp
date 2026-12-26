// Domain: federation
// A request that waited in the queue outlives the token it came with (60 s at most). Right before it runs, this
// node asks the site that sent it for a new one, for exactly the same request; that site only answers for what its
// administrator sent, and Cernere looks at the grant again (src/federation/security/reauthorization*.ts,
// operations/reauthorize-queued.ts, reauthorize-routes.ts).
#pragma once

#include "federation/inbound_auth.hpp"
#include "federation/mesh_client.hpp"
#include "operations/permits.hpp"
#include "operations/store.hpp"

#include <functional>
#include <string>

namespace excubitor::operations {

inline constexpr const char* kReauthorizePath = "/api/v1/federation/operations/reauthorize";
/** The meta key of the SHA-256 of the body a request came with. */
inline constexpr const char* kRequestDigestMeta = "request_digest";
/** The meta key of the name the asking site knows a request under that came over the connection between services. */
inline constexpr const char* kSiteApprovalMeta = "site_approval";

/** executionProofTarget: what is signed, so that the new token is good for this one run only. */
federation::SignedRequest execution_target(const ApprovedScope& approved);

struct ReauthorizeDeps {
    const env::Reader* env = nullptr;
    federation::PeerStore* peers = nullptr;
    const federation::MeshClient* client = nullptr;
    federation::InboundAuth* auth = nullptr;
    std::function<long long()> now_ms;
    /** The same question over the connection between services: `peer` may ask again whether `approved` may run. */
    std::function<Denial(const federation::PeerLink& peer, const ApprovedScope& approved)> renew = {};
};

/** reauthorizeQueuedOperation: the receiving side. */
Denial reauthorize_queued(const Record& operation, const ReauthorizeDeps& deps);

/** issueReauthorizationHeaders: the asking side. {"<header>": "<value>"}. Throws when Cernere says no or is away. */
Json issue_execution_headers(const std::string& peer_id, const ApprovedScope& approved, const ReauthorizeDeps& deps);

/** ReauthorizationRequestSchema */
std::optional<ApprovedScope> parse_reauthorization(const Json& body);

} // namespace excubitor::operations
