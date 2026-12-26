// Domain: service-chain
// @spec サービスの作業チェーン / サービスへの口
// The entrance for other services (AIFormat protocol/service-transport.md): this service's place in Celeritas on this
// machine, named `excubitor`. Who may come in, and whether a request is the caller's own, is what Cernere's register says
// (Cernere spec/interface/service-link.md); portus::ServiceTrust checks it, portus::ServiceSession keeps it up to date.
#pragma once

#include <celeritas/chain_client.hpp>
#include <celeritas/node.hpp>
#include <lapilli/json.hpp>
#include <portus/service_session.hpp>
#include <portus/service_trust.hpp>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::chain {

/** Begins the name a caller's chains are kept under that came over HTTPS with a token of this service's own. */
inline constexpr const char* kTokenCallerPrefix = "secret-agent-";

/** `serviceLink` in the runtime config of `excubitor` (config.enc). */
struct ServiceLink {
    /** The name Cernere registered this Excubitor with: each site has its own. */
    std::string service = "excubitor";
    /** Ed25519, PEM. Secret. */
    std::string private_key;
    /** The SHA-256 of Cernere's public key; two while Cernere changes it. */
    std::vector<std::string> authority_keys;
    /** wss://…; empty: Cernere is on this machine. */
    std::string authority_url;
    /** Of this service's registration at Cernere. */
    std::string client_id;
    /** Secret. */
    std::string client_secret;
    /** Where other machines come in; unset: only this machine. */
    std::optional<celeritas::RemoteListener> listen = {};

    struct Read;
};
struct ServiceLink::Read {
    std::optional<ServiceLink> link;
    /** Why there is none. Never a value. */
    std::string reason;
};
ServiceLink::Read read_service_link(const std::optional<lapilli::Json>& runtime_config);

/** The names on this machine, which a test makes its own. */
struct ServiceNodeNames {
    std::string own = "excubitor";
    std::string authority = "cernere";
};

/** Thread-safety: thread-safe, except open(), stop() and the destructor, which are the owner's; what makes requests to others is over before stop(). Reentrancy: `log` is called without a lock held. */
class ServiceNode {
public:
    /** `log`: never with a credential. */
    ServiceNode(ServiceLink link, ServiceNodeNames names, std::function<void(const std::string&)> log);
    ~ServiceNode() { stop(); }
    ServiceNode(const ServiceNode&) = delete;
    ServiceNode& operator=(const ServiceNode&) = delete;

    /** Once. Until Cernere told the register, no one but Cernere is let in. Throws std::exception when the key or the name cannot be used. */
    void open(std::vector<celeritas::Operation> operations);
    /** Lets no one in any more and waits for the operations under way. */
    void stop();
    /** Cernere's register gives the service this scope. */
    [[nodiscard]] bool has_scope(const std::string& service, const std::string& scope) const { return trust_.has_scope(service, scope); }
    /** The key is one the service connects with, by the register that holds now. */
    [[nodiscard]] bool is_key_of(const std::string& service, const std::string& key_sha256) const { return trust_.service_for_key(key_sha256) == service; }
    /** The port other machines come in at; 0: none. */
    [[nodiscard]] std::uint16_t remote_port() const { return node_ ? node_->remote_port() : 0; }

    /** What follows the chains at another service, one for each address; null before open() and after stop(). */
    [[nodiscard]] std::shared_ptr<celeritas::ChainClient> chains_at(const celeritas::PeerAddress& address);
    /** The credential for one request to it; empty while Cernere gives none. May wait for Cernere. */
    [[nodiscard]] std::string credential(const std::string& service) const { return is_open() ? session_->token_for(service).value_or("") : std::string(); }
    /** One request that is answered once. */
    [[nodiscard]] celeritas::Answer call(const celeritas::PeerAddress& address, std::uint16_t operation, std::uint16_t contract_version, const portus::Json& params,
                                         std::chrono::milliseconds wait) const;
    /** open() went well and stop() did not come: requests to others can be made. */
    [[nodiscard]] bool is_open() const { return opened_; }

    /** The register that holds; empty before the first. */
    [[nodiscard]] std::string revision() const { return trust_.revision(); }

private:
    portus::ServiceLinkAnswer ask(portus::ServiceLinkOperation operation, const std::string& service_auth, const portus::Json& params, std::chrono::milliseconds wait) const;

    const ServiceLink link_;
    const ServiceNodeNames names_;
    const std::function<void(const std::string&)> log_;
    portus::ServiceTrust trust_;
    std::unique_ptr<celeritas::Node> node_;
    std::unique_ptr<portus::ServiceSession> session_;
    /** Set last by open(): what other threads look at before they use the two above. */
    std::atomic<bool> opened_ = false;
    std::mutex clients_mutex_;
    /** By service and URL. */
    std::map<std::pair<std::string, std::string>, std::shared_ptr<celeritas::ChainClient>> clients_;
};

} // namespace excubitor::chain
