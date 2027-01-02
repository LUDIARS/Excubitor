// Domain: federation
#include "federation/mesh_node.hpp"

#include "secrets/agent_token.hpp"

#include <algorithm>
#include <chrono>

namespace excubitor::federation {
namespace {

long long system_now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

} // namespace

MeshNode::MeshNode(const env::Reader& env, db::SharedDatabase& database, Fetch fetch)
    : env_(env), peers_(database, env), client_({&env, local_node_name(env), [this] { return mesh_token(); }, system_now_ms, std::move(fetch)}) {}

std::string MeshNode::mesh_token() const { return secrets::read_mesh_token(env_); }

std::vector<RemotePeer> MeshNode::monitoring_peers() {
    try {
        const auto policy = read_mesh_policy(env_);
        if (!policy.config || mesh_token().empty()) return {};
        auto peers = peers_.monitoring_metadata();
        std::erase_if(peers, [&policy](const RemotePeer& peer) {
            return !policy.legacy_monitor(peer.id) || !is_monitoring_url(peer.base_url);
        });
        return peers;
    } catch (const MeshError&) {
        return {};
    }
}

} // namespace excubitor::federation
