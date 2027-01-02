// Domain: local-control
// @spec Local control operations and test plan
// Unix-domain socket client; poll() carries the idle timeout. SIGPIPE is never raised
// (MSG_NOSIGNAL on Linux, SO_NOSIGPIPE on macOS).
#ifndef _WIN32
#include "local_control/connection.hpp"
#include "local_control/private_peer.hpp"

#include "common/errno_name.hpp"
#include "local_control/transport.hpp"

#include <cerrno>
#include <cstring>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace excubitor::local_control {
namespace {

using std::chrono::milliseconds;

#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

int poll_millis(std::optional<milliseconds> timeout) {
    if (!timeout) return -1;
    return static_cast<int>(timeout->count() < 0 ? 0 : timeout->count());
}

class SocketConnection final : public Connection {
public:
    explicit SocketConnection(int fd) : fd_(fd) {}
    SocketConnection(const SocketConnection&) = delete;
    SocketConnection& operator=(const SocketConnection&) = delete;
    ~SocketConnection() override { close(fd_); }

#ifdef __linux__
    bool installed_supervisor() const override {
        ucred peer{};
        socklen_t size=sizeof(peer);
        return !getsockopt(fd_,SOL_SOCKET,SO_PEERCRED,&peer,&size) && size==sizeof(peer) &&
               peer.uid==geteuid() && installed_peer(peer.pid,"excubitor-supervisor");
    }
#endif

    void write_all(std::string_view data, std::optional<milliseconds> timeout) override {
        while (!data.empty()) {
            wait_for(POLLOUT, timeout);
            const ssize_t sent = send(fd_, data.data(), data.size(), kSendFlags);
            if (sent < 0) {
                if (errno == EINTR || errno == EAGAIN) continue;
                throw TransportError("write " + errors::posix_errno_name(errno));
            }
            data.remove_prefix(static_cast<std::size_t>(sent));
        }
    }

    std::optional<std::string> read_some(std::optional<milliseconds> timeout) override {
        char buffer[16384];
        while (true) {
            wait_for(POLLIN, timeout);
            const ssize_t received = recv(fd_, buffer, sizeof buffer, 0);
            if (received > 0) return std::string(buffer, static_cast<std::size_t>(received));
            if (received == 0) return std::nullopt;
            if (errno == EINTR || errno == EAGAIN) continue;
            throw TransportError("read " + errors::posix_errno_name(errno));
        }
    }

private:
    void wait_for(short events, std::optional<milliseconds> timeout) {
        pollfd entry{fd_, events, 0};
        while (true) {
            const int ready = poll(&entry, 1, poll_millis(timeout));
            if (ready > 0) return;
            if (ready == 0) throw IdleTimeout{};
            if (errno != EINTR) throw TransportError("poll " + errors::posix_errno_name(errno));
        }
    }

    int fd_;
};

} // namespace

std::unique_ptr<Connection> connect_endpoint(const std::string& endpoint, std::optional<milliseconds> timeout) {
    (void)timeout;  // a Unix-socket connect completes or fails at once
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (endpoint.size() >= sizeof address.sun_path) {
        throw TransportError("connect ENAMETOOLONG " + endpoint);
    }
    std::memcpy(address.sun_path, endpoint.c_str(), endpoint.size() + 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) throw TransportError("connect " + errors::posix_errno_name(errno) + " " + endpoint);
#ifdef SO_NOSIGPIPE
    const int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
#endif
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes sockaddr* (§C2.5)
    if (connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
        const int error = errno;
        close(fd);
        throw TransportError("connect " + errors::posix_errno_name(error) + " " + endpoint);
    }
    return std::make_unique<SocketConnection>(fd);
}

} // namespace excubitor::local_control
#endif
