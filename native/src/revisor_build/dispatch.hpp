// Domain: federation
// The asking side of a build (src/revisor-build/source.ts and ingestRevisorBuild of revisor.ts): Revisor writes a
// request into its exchange folder and asks this node to send it ("dispatch"), then to fetch the result
// ("reconcile"). A request goes to one peer, once; when nobody knows whether it arrived, only the result is asked
// for. Whether a result counts is for Revisor to say: `revisor cloud-build ingest`.
#pragma once

#include "federation/mesh_client.hpp"
#include "operations/permits.hpp"
#include "revisor_build/build_request.hpp"

#include <functional>
#include <optional>
#include <string>

namespace excubitor::revisor_build {

struct DispatchInput {
    std::string request_id;
    /** Revisor's exchange folder. */
    std::string exchange;
    /** Revisor's checkout. */
    std::string revisor;
    /** The peer that builds for macOS. */
    std::optional<std::string> peer_id;
    /** Send nothing new. */
    bool reconcile_only = false;
};

struct DispatchDeps {
    federation::PeerStore* peers = nullptr;
    std::function<federation::PeerCallResult(const federation::RemotePeer& peer, const federation::MeshClient::Call& call)> call;
    operations::Approvals* approvals = nullptr;
    std::function<long long()> now_ms;
    /** Revisor's verdict on the result in a folder. Throws. */
    std::function<Json(const std::string& revisor, const std::string& exchange, const std::string& directory)> ingest;
    /** `call` for a build over the connection between services (operations/site_client.hpp); nullopt: the peer has no link. Unset: none has. */
    std::function<std::optional<federation::PeerCallResult>(const federation::RemotePeer& peer, const std::string& operation_id, const std::string& body)> request_linked = {};
    std::function<std::optional<federation::PeerCallResult>(const federation::RemotePeer& peer, const std::string& operation_id)> read_linked = {};
};

/** dispatchBuild: {"status", "reason"?, "operationId"?, "verdict"?}. Throws BuildError. */
Json dispatch_build(const DispatchInput& input, const DispatchDeps& deps);

/** `node <revisor>/src/cli.mjs cloud-build ingest`: the verdict it prints. Throws BuildError. */
Json ingest_with_revisor(const std::string& node, const std::string& revisor, const std::string& exchange, const std::string& directory);

} // namespace excubitor::revisor_build
