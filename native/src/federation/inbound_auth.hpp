// Who sends a request from another node (src/federation/peer-auth.ts, security/cr-request-auth.ts,
// nonce-cache.ts, security/nonce-store.ts). Two ways in: a workload Cernere vouches for now, over HTTPS, with a
// proof of its own key (cr-v1), or, for the two monitoring routes only, the shared mesh token.
#pragma once

#include "backend/http_relay.hpp"
#include "db/shared_database.hpp"
#include "federation/mesh_claims.hpp"
#include "federation/mesh_client.hpp"
#include "federation/mesh_proof.hpp"

#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <variant>

namespace excubitor::federation {

/** createNonceCache: remembers a nonce for `retention_ms`, in memory. */
class NonceCache {
public:
    explicit NonceCache(long long retention_ms) : retention_ms_(retention_ms) {}
    /** false when it was used already. */
    bool remember(const std::string& nonce, long long now_ms);
    std::size_t size() const;

private:
    long long retention_ms_;
    mutable std::mutex mutex_;
    std::map<std::string, long long> seen_;
    long long pruned_at_ = 0;
};

/** rememberMeshNonce: in the database, so that a restart forgets none. */
bool remember_mesh_nonce(db::SharedDatabase& database, const std::string& subject, const std::string& nonce, long long expires_at, long long now_ms);

struct Refusal {
    int status = 401;
    std::string error;
};

struct InboundAuthDeps {
    const env::Reader* env = nullptr;
    PeerStore* peers = nullptr;
    const MeshClient* client = nullptr;
    db::SharedDatabase* database = nullptr;
    /** The shared token this node gave to its peers. */
    std::function<std::string()> mesh_token;
    std::function<long long()> now_ms;
};

/** Safe for several threads. One object for every listener, so that a nonce counts once. */
class InboundAuth {
public:
    explicit InboundAuth(InboundAuthDeps deps);

    /** requireMutualPeer. `https`: the connection itself was TLS. */
    std::variant<Caller, Refusal> authenticate(const backend::LocalRequest& request, bool https, std::size_t max_body = 64 * 1024);

    /** The headers `peer` answered a reauthorization with, over the signed `target` (its time and nonce are in the headers). */
    std::variant<Caller, Refusal> authenticate_execution(const backend::LocalRequest& headers, SignedRequest target, const MeshConfig& config,
                                                         const RemotePeer& peer);

private:
    /** `expected`: the one peer it must be. */
    std::variant<Caller, Refusal> workload(const backend::LocalRequest& request, const MeshConfig& config, const SignedRequest& parts,
                                           const std::string& signature, bool https, const std::string* expected = nullptr);
    /** The caller as Cernere and the administrator's file describe it now. Throws. */
    Caller refreshed(Caller caller, const std::string& token) const;
    std::variant<Caller, Refusal> legacy(const backend::LocalRequest& request, const MeshPolicy& policy, const SignedRequest& parts,
                                         const std::string& signature, const std::string& path);

    InboundAuthDeps deps_;
    NonceCache legacy_nonces_;
};

/** The caller as Node's requireMutualPeer takes it from this process (x-excubitor-native-caller), base64url JSON. */
std::string caller_header(const Caller& caller);

} // namespace excubitor::federation
