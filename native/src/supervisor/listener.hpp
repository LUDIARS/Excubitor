// Domain: local-control
// The accepting side of the local-control endpoint: a named pipe on Windows (every instance
// overlapped, the first with FILE_FLAG_FIRST_PIPE_INSTANCE so a second owner fails like libuv's
// EADDRINUSE, remote clients refused) and a 0600 Unix socket elsewhere (with server.ts's startup
// lock and stale-socket recovery). One stop signal ends accept() and every stream's waits.
#pragma once

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace excubitor::supervisor {

/** listen() failed; code is the Node error code (EADDRINUSE, EACCES, ...). */
class ListenError : public std::runtime_error {
public:
    ListenError(std::string code, const std::string& message) : std::runtime_error(message), code_(std::move(code)) {}
    [[nodiscard]] const std::string& code() const { return code_; }

private:
    std::string code_;
};

class Stream {
public:
    virtual long long peer_pid() const { return 0; }
    virtual ~Stream() = default;
    /** Received bytes; nullopt when the peer closed, the stream failed or the listener stopped. */
    virtual std::optional<std::string> read_some() = 0;
    /** False when the peer is gone or the listener stopped. */
    virtual bool write_all(std::string_view data) = 0;
};

class Listener {
public:
    virtual ~Listener() = default;
    /** The next client; nullptr once stopped. Throws ListenError for a failure of the endpoint itself. */
    virtual std::unique_ptr<Stream> accept() = 0;
    /** Wakes accept() and every stream's waits; idempotent. */
    virtual void stop() = 0;
    /** Removes what listen created (the Unix socket file). Call after every stream is gone. */
    virtual void release() = 0;
};

/** Binds the endpoint. Throws ListenError. */
std::unique_ptr<Listener> listen_endpoint(const std::string& endpoint);

} // namespace excubitor::supervisor
