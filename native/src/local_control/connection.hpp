// Domain: local-control
// A connected local-control stream (named pipe on Windows, Unix socket elsewhere). Each platform
// file implements connect_endpoint(); errors are TransportError with Node's message text.
#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

namespace excubitor::local_control {

/** Thrown by read_some() when the idle timeout passes with no data. */
struct IdleTimeout {};

class Connection {
public:
    virtual ~Connection() = default;
#ifdef __linux__
    virtual bool installed_supervisor() const { return false; }
#endif
    virtual void write_all(std::string_view data, std::optional<std::chrono::milliseconds> timeout) = 0;
    /** Received bytes; nullopt when the peer closed. Throws IdleTimeout / TransportError. */
    virtual std::optional<std::string> read_some(std::optional<std::chrono::milliseconds> timeout) = 0;
};

/** Throws IdleTimeout / TransportError("connect <CODE> <endpoint>"). */
std::unique_ptr<Connection> connect_endpoint(const std::string& endpoint,
                                             std::optional<std::chrono::milliseconds> timeout);

} // namespace excubitor::local_control
