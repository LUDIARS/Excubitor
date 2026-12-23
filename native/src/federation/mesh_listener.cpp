#include "federation/mesh_listener.hpp"

#include "backend/catalog_state.hpp"
#include "common/json_fields.hpp"

#include <algorithm>

namespace excubitor::federation {

std::optional<int> mesh_port_of(const Json& catalog) {
    const Json* own = backend::find_service(catalog, "excubitor");
    if (own == nullptr) return std::nullopt;
    for (const Json& port : fields::list(*own, "ports")) {
        if (fields::text(port, "role") != "federation") continue;
        const auto number = fields::number(port, "port");
        return number ? std::optional(static_cast<int>(*number)) : std::nullopt;
    }
    return std::nullopt;
}

MeshListener::MeshListener(MeshListenerOptions options)
    : options_(std::move(options)), config_(read_listen_config(*options_.env, options_.default_port)) {
    if (config_.error) {
        options_.log(50, "federation listener not started: invalid configuration", Json{{"err", *config_.error}});
        return;
    }
    if (config_.addresses.empty()) return;
    // A certificate is given or it is not; none is made here.
    const std::string certificate = options_.env->get("EXCUBITOR_FEDERATION_TLS_CERT_FILE").value_or("");
    const std::string key = options_.env->get("EXCUBITOR_FEDERATION_TLS_KEY_FILE").value_or("");
    try {
        if (certificate.empty() != key.empty()) throw std::runtime_error("both TLS files required");
        if (!certificate.empty()) tls_ = backend::load_tls_identity(certificate, key);
    } catch (const std::exception& error) {
        config_.addresses.clear();
        config_.error = "invalid federation TLS configuration";
        options_.log(50, "federation listener not started: invalid configuration", Json{{"err", error.what()}});
    }
}

void MeshListener::start() {
    if (config_.addresses.empty()) return;
    bind_missing();
    monitor::PeriodicOptions options;
    options.run = [this] { bind_missing(); };
    options.interval = [this] { return options_.retry; };
    options.on_error = [this](const std::string& error) { options_.log(40, "federation listener retry failed", Json{{"err", error}}); };
    options.initial_delay = options_.retry;
    retry_ = std::make_unique<monitor::PeriodicTask>(std::move(options));
    retry_->start();
}

void MeshListener::bind_missing() {
    constexpr std::size_t kMaxConnections = 64;
    for (const auto& address : config_.addresses) {
        const std::string key = address.key();
        {
            std::lock_guard lock(mutex_);
            const bool bound = std::any_of(servers_.begin(), servers_.end(), [&key](const auto& entry) { return entry.first == key; });
            if (bound) continue;
        }
        backend::RelayOptions relay;
        relay.host = address.host;
        relay.port = address.port;
        relay.tls = tls_;
        relay.max_connections = kMaxConnections;
        relay.body_bytes = options_.body_bytes;
        relay.body_limit = options_.body_limit;
        relay.upstream_port = options_.upstream_port;
        relay.local = [this](const backend::LocalRequest& request) { return answer(request); };
        auto server = std::make_unique<backend::RelayServer>(std::move(relay));
        try {
            server->listen();
        } catch (const std::exception& error) {
            options_.log(40, "federation listener bind failed; will retry", Json{{"address", key}, {"err", error.what()}});
            continue;
        }
        server->start();
        options_.log(30, "federation listener bound", Json{{"address", key}});
        std::lock_guard lock(mutex_);
        servers_.emplace_back(key, std::move(server));
    }
}

std::optional<backend::LocalResponse> MeshListener::answer(const backend::LocalRequest& request) const {
    if (config_.guard.allows(request.remote_address)) return options_.handle(request);
    options_.log(40, "federation listener rejected connection from outside the allowlist",
                 Json{{"remote", normalize_address(request.remote_address)}, {"path", request.path}});
    backend::LocalResponse refused;
    refused.status = 403;
    refused.body = R"({"error":"forbidden"})";
    return refused;
}

void MeshListener::stop() {
    if (retry_) retry_->stop();
    std::vector<std::pair<std::string, std::unique_ptr<backend::RelayServer>>> servers;
    {
        std::lock_guard lock(mutex_);
        servers.swap(servers_);
    }
    for (auto& [key, server] : servers) server->stop();
}

ListenerStatus MeshListener::status() const {
    ListenerStatus out;
    out.enabled = !config_.addresses.empty();
    out.error = config_.error;
    std::lock_guard lock(mutex_);
    for (const auto& [key, server] : servers_) out.listening.push_back(key);
    return out;
}

} // namespace excubitor::federation
