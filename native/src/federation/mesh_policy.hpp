// Domain: federation
// Who may talk to this node and how it proves itself to the others (src/federation/security/config.ts,
// legacy-monitor.ts, legacy-monitor-store.ts): the administrator's file EXCUBITOR_MESH_SECURITY_FILE, or the
// migration switch that keeps monitoring with the shared token alive until that file exists. Both are read on
// every request, so taking a peer out works at once. The errors are the codes the API answers.
#pragma once

#include "common/env.hpp"

#include <lapilli/json.hpp>

#include <functional>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::federation {

using lapilli::Json;

inline constexpr const char* kMeshNotConfigured = "mesh_security_not_configured";

class MeshError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/** Cernere gave no verdict (no answer, a timeout, 5xx): neither a yes nor a revocation. */
class AuthorityUnavailable : public MeshError {
public:
    AuthorityUnavailable() : MeshError("authority_unavailable") {}
};

/** Where a peer's Excubitor is in the connections between services (chain/service_node.hpp). */
struct PeerLink {
    /** The name Cernere registered it with. */
    std::string service;
    /** wss://… */
    std::string url;
};

struct PeerPolicy {
    /** disabled, legacy-monitor or cr-v1 */
    std::string mode;
    /** cr-v1: the peer's workload ("host/excubitor"), which is its audience too. */
    std::string subject;
    /** cr-v1: set once both sides are new enough; requests to it then go over the connection between services. */
    std::optional<PeerLink> link = {};
};

struct MeshConfig {
    std::string subject;
    std::string client_id_env;
    std::string client_secret_env;
    /** One of the two. */
    std::optional<std::string> private_key_env;
    std::optional<std::string> private_key_file;
    std::string token_url;
    std::string introspection_url;
    std::optional<std::string> concordia_audience;
    /** By remote_peers.id, in the file's order. */
    std::vector<std::pair<std::string, PeerPolicy>> peers;
    /** Repository -> SHA-256 of the bundle an administrator approved. */
    std::map<std::string, std::string> artifacts;

    [[nodiscard]] const PeerPolicy* peer(const std::string& id) const;
    /** The id of the peer that is this service; nullopt for any other service. */
    [[nodiscard]] std::optional<std::string> linked_peer(const std::string& service) const;
};

struct MeshPolicy {
    /** Unset: the migration switch is on, for the reason below. */
    std::optional<MeshConfig> config;
    std::string enabled_at;
    std::string reason;

    /** allowsLegacyMonitorPeer */
    [[nodiscard]] bool legacy_monitor(const std::string& peer_id) const;
};

/** MeshSecuritySchema. Throws MeshError. */
MeshConfig parse_mesh_config(const std::string& text);
/** Throws MeshError(kMeshNotConfigured) without the variable, another one when the file is no good. */
MeshConfig read_mesh_config(const env::Reader& env);
/** EXCUBITOR_MESH_LEGACY_MONITOR_FILE, else <config dir>/mesh-legacy-monitor.json. */
std::string legacy_monitor_path(const env::Reader& env);
/** readMeshAuthPolicy. Throws MeshError. */
MeshPolicy read_mesh_policy(const env::Reader& env);

/** isLegacyMonitorRequest: the two reading routes the shared token still opens. */
bool is_legacy_monitor_request(const std::string& method, const std::string& path);
/** describeMeshAuth: the state for the screen and the start log, without credentials. */
Json describe_mesh_auth(const env::Reader& env, bool enabled = true, bool has_existing_token = true);

/** requiredCredential. Throws MeshError. */
std::string mesh_credential(const env::Reader& env, const std::string& name);
/** localPrivateKey: the PEM of this node's proof key; a file others may read is refused. Throws MeshError. */
std::string mesh_private_key(const env::Reader& env, const MeshConfig& config);

/** WorkloadId: "part/part" */
bool is_workload_id(const std::string& text);

} // namespace excubitor::federation
