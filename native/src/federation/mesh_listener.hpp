// Domain: federation
// The one door for other nodes (src/federation/listener.ts): this node's addresses in the private network
// (Tailscale, Cloudflare Mesh), nothing but the routes for peers behind it, and only connections from the allowed
// ranges. HTTPS when EXCUBITOR_FEDERATION_TLS_CERT_FILE and _KEY_FILE name a certificate. An address that is not
// there yet (the VPN comes up later) is tried again every 30 s.
#pragma once

#include "backend/http_relay.hpp"
#include "federation/health_payload.hpp"
#include "federation/listen_config.hpp"
#include "monitor/periodic.hpp"

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace excubitor::federation {

struct MeshListenerOptions {
    const env::Reader* env = nullptr;
    /** The federation port the catalog gives Excubitor. */
    std::optional<int> default_port;
    /** The routes for peers. */
    std::function<backend::LocalResponse(const backend::LocalRequest&)> handle;
    /** The most a body may hold, by path. */
    std::function<std::size_t(const std::string& path)> body_limit;
    std::size_t body_bytes = 64 * 1024;
    std::function<void(int level, const std::string& message, const Json& fields)> log;
    std::chrono::milliseconds retry{30'000};
};

/** Thread-safety: thread-safe (status() and the answers), except start() and stop(), which are the owner's. Reentrancy: never stop() from an answer, it waits for that thread. */
class MeshListener {
public:
    explicit MeshListener(MeshListenerOptions options);
    ~MeshListener() { stop(); }

    /** Tries every address once, then again in the background until each is bound. */
    void start();
    void stop();
    [[nodiscard]] ListenerStatus status() const;

private:
    void bind_missing();
    std::optional<backend::LocalResponse> answer(const backend::LocalRequest& request) const;

    MeshListenerOptions options_;
    ListenConfig config_;
    std::shared_ptr<backend::TlsIdentity> tls_;
    mutable std::mutex mutex_;
    std::vector<std::pair<std::string, std::unique_ptr<backend::RelayServer>>> servers_;
    std::unique_ptr<monitor::PeriodicTask> retry_;
};

/** federationPortFromCatalog: the port of role "federation" of the service excubitor. */
std::optional<int> mesh_port_of(const Json& catalog);

} // namespace excubitor::federation
