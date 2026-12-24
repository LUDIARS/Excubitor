// Domain: intrusion
// The public entrance (src/intrusion/gateway.ts, proxy.ts): a listener of its own on 127.0.0.1 that cloudflared leads every public
// host name to. It knows only the hosts and origins of the settings, asks the guard about every request and passes it on, body and
// answer flowing as they come, WebSockets included. The pages of Excubitor itself are not here.
#pragma once

#include "intrusion/access_log.hpp"
#include "intrusion/guard.hpp"

#include <functional>
#include <memory>
#include <string>

namespace excubitor::intrusion {

struct GatewayOptions {
    Config config;
    /** 0: any free one (tests). */
    int port = 0;
    Guard* guard = nullptr;
    std::function<long long()> now_ms;
    std::function<std::string()> new_id;
    /** Every request for a known host, before it is judged. May be empty. */
    std::function<void(const Access& access, const Visitor& visitor)> on_access;
    /** Told what was thrown while a connection was served; only that connection ends. May be empty. */
    std::function<void(const std::string& message)> on_failure;
};

class Gateway {
public:
    explicit Gateway(GatewayOptions options);
    ~Gateway();
    Gateway(const Gateway&) = delete;
    Gateway& operator=(const Gateway&) = delete;

    /** Throws std::runtime_error when the port cannot be opened. */
    void start();
    /** Ends every connection that is open now; may be called from the guard. */
    void close_connections();
    void stop();
    [[nodiscard]] int port() const;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace excubitor::intrusion
