// Domain: local-control
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
// Unix-socket listener, following server.ts: a mkdir startup lock (owner pid + token; a dead
// owner's or a 30 s old ownerless lock is moved aside and removed) serialises stale-socket
// probing, unlink and bind; an existing socket that still accepts connections (or does not
// refuse within 250 ms) is EADDRINUSE; the bound socket is chmod 0600 and removed on release.
#ifndef _WIN32
#include "supervisor/listener.hpp"

#include "lapilli/fs.hpp"
#include "lapilli/json.hpp"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <random>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>

#include <atomic>

namespace excubitor::supervisor {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;

constexpr auto kLockWait = 5000ms;
constexpr auto kLockStale = 30000ms;

std::string random_token() {
    std::random_device device;
    std::string token;
    const char* hex = "0123456789abcdef";
    for (int i = 0; i < 32; ++i) token += hex[device() % 16];
    return token;
}

std::string errno_code(int error) {
    switch (error) {
    case EADDRINUSE: return "EADDRINUSE";
    case EACCES: return "EACCES";
    case EPERM: return "EPERM";
    case ENOENT: return "ENOENT";
    case ENAMETOOLONG: return "ENAMETOOLONG";
    default: return "EIO";
    }
}

[[noreturn]] void fail(const std::string& syscall, int error, const std::string& endpoint) {
    const std::string code = errno_code(error);
    throw ListenError(code, syscall + " " + code + " " + endpoint);
}

sockaddr_un address_of(const std::string& endpoint) {
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (endpoint.size() >= sizeof address.sun_path) fail("listen", ENAMETOOLONG, endpoint);
    std::memcpy(address.sun_path, endpoint.c_str(), endpoint.size() + 1);
    return address;
}

/** A service started here would keep the endpoint alive after this process is gone, and the next supervisor would find it taken. */
int kept_here(int fd) {
    if (fd >= 0) fcntl(fd, F_SETFD, FD_CLOEXEC);
    return fd;
}

bool pid_is_alive(long long pid) { return kill(static_cast<pid_t>(pid), 0) == 0 || errno == EPERM; }

/** True when something accepts connections on the socket (or does not answer within 250 ms). */
bool endpoint_accepts(const std::string& endpoint) {
    const int fd = kept_here(socket(AF_UNIX, SOCK_STREAM, 0));
    if (fd < 0) fail("socket", errno, endpoint);
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
    const sockaddr_un address = address_of(endpoint);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes sockaddr* (§C2.5)
    int result = connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address);
    bool active = true;
    if (result != 0) {
        if (errno == ECONNREFUSED || errno == ENOENT) {
            active = false;
        } else if (errno == EINPROGRESS || errno == EAGAIN) {
            pollfd waiting{fd, POLLOUT, 0};
            if (poll(&waiting, 1, 250) > 0) {
                int error = 0;
                socklen_t length = sizeof error;
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length);
                active = !(error == ECONNREFUSED || error == ENOENT);
            }
        } else {
            const int error = errno;
            ::close(fd);
            fail("connect", error, endpoint);
        }
    }
    ::close(fd);
    return active;
}

class StartupLock {
public:
    explicit StartupLock(const std::string& endpoint)
        : lock_(endpoint + ".startup-lock"), owner_(lock_ / "owner.json") {
        const auto deadline = std::chrono::steady_clock::now() + kLockWait;
        while (true) {
            if (mkdir(lock_.c_str(), 0700) == 0) {
                token_ = random_token();
                try {
                    lapilli::fs::write_file(owner_, lapilli::json::stringify(Json{{"pid", getpid()}, {"token", token_}}),
                                            false);
                } catch (...) {
                    std::error_code ignored;
                    fs::remove_all(lock_, ignored);
                    throw;
                }
                return;
            }
            if (errno != EEXIST) fail("mkdir", errno, lock_.string());
            if (recover_stale()) continue;
            if (std::chrono::steady_clock::now() >= deadline) {
                throw ListenError("EADDRINUSE", "local-control endpoint startup is already in progress: " + endpoint);
            }
            std::this_thread::sleep_for(25ms);
        }
    }
    StartupLock(const StartupLock&) = delete;
    StartupLock& operator=(const StartupLock&) = delete;
    ~StartupLock() {
        const auto owner = lapilli::fs::read_file(owner_, 4096);
        if (owner.status != lapilli::fs::ReadStatus::ok) return;
        const auto parsed = lapilli::json::try_parse(owner.bytes);
        if (parsed && parsed->is_object() && parsed->value("token", "") == token_) {
            std::error_code ignored;
            fs::remove_all(lock_, ignored);
        }
    }

private:
    using Json = lapilli::Json;

    /** Moves a dead owner's (or an old ownerless) lock aside; true when the caller should retry at once. */
    bool recover_stale() {
        struct stat info {};
        if (stat(lock_.c_str(), &info) != 0) return errno == ENOENT;
        long long pid = 0;
        const auto owner = lapilli::fs::read_file(owner_, 4096);
        if (owner.status == lapilli::fs::ReadStatus::ok) {
            const auto parsed = lapilli::json::try_parse(owner.bytes);
            if (parsed && parsed->is_object() && parsed->contains("pid") && (*parsed)["pid"].is_number_integer()) {
                pid = (*parsed)["pid"].get<long long>();
            }
        }
        const auto age = std::chrono::system_clock::now() - std::chrono::system_clock::from_time_t(info.st_mtime);
        const bool alive = pid > 0 && pid_is_alive(pid);
        if (alive || (pid <= 0 && age < kLockStale)) return false;
        const fs::path quarantine = lock_.string() + ".stale-" + std::to_string(getpid()) + "-" + random_token();
        if (rename(lock_.c_str(), quarantine.c_str()) == 0) {
            std::error_code ignored;
            fs::remove_all(quarantine, ignored);
        }
        return true;
    }

    fs::path lock_;
    fs::path owner_;
    std::string token_;
};

class SocketStream final : public Stream {
public:
    SocketStream(int fd, int stop) : fd_(fd), stop_(stop) {}
    ~SocketStream() override { ::close(fd_); }

#ifdef __linux__
    long long peer_pid() const override {
        ucred peer{};
        socklen_t length=sizeof(peer);
        if (getsockopt(fd_,SOL_SOCKET,SO_PEERCRED,&peer,&length)!=0 ||
            length!=sizeof(peer) || peer.uid!=geteuid()) return 0;
        return peer.pid;
    }
#endif
    std::optional<std::string> read_some() override {
        if (!wait(POLLIN)) return std::nullopt;
        char buffer[16384];
        const ssize_t read = recv(fd_, buffer, sizeof buffer, 0);
        if (read <= 0) return std::nullopt;
        return std::string(buffer, static_cast<std::size_t>(read));
    }

    bool write_all(std::string_view data) override {
        while (!data.empty()) {
            if (!wait(POLLOUT)) return false;
            const ssize_t written = send(fd_, data.data(), data.size(), MSG_NOSIGNAL);
            if (written < 0) {
                if (errno == EAGAIN || errno == EINTR) continue;
                return false;
            }
            data.remove_prefix(static_cast<std::size_t>(written));
        }
        return true;
    }

private:
    bool wait(short events) {
        while (true) {
            pollfd fds[2] = {{fd_, events, 0}, {stop_, POLLIN, 0}};
            if (poll(fds, 2, -1) < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (fds[1].revents != 0) return false;
            return fds[0].revents != 0;
        }
    }

    int fd_;
    int stop_;
};

class SocketListener final : public Listener {
public:
    explicit SocketListener(const std::string& endpoint) : endpoint_(endpoint) {
        if (pipe(stop_pipe_) != 0) fail("pipe", errno, endpoint);
        for (const int end : stop_pipe_) kept_here(end);
        try {
            bind_endpoint();
        } catch (...) {
            release();
            ::close(stop_pipe_[0]);
            ::close(stop_pipe_[1]);
            throw;
        }
    }

    void bind_endpoint() {
        // The lock directory sits beside the socket, so the parent must exist first (mode 0700).
        const fs::path parent = fs::path(endpoint_).parent_path();
        if (!parent.empty() && mkdir(parent.c_str(), 0700) != 0 && errno != EEXIST) {
            std::error_code ignored;
            fs::create_directories(parent, ignored);
        }
        StartupLock lock(endpoint_);
        struct stat info {};
        if (lstat(endpoint_.c_str(), &info) == 0) {
            if (endpoint_accepts(endpoint_)) {
                throw ListenError("EADDRINUSE", "local-control endpoint is already active: " + endpoint_);
            }
            if (unlink(endpoint_.c_str()) != 0 && errno != ENOENT) fail("unlink", errno, endpoint_);
        }
        fd_ = kept_here(socket(AF_UNIX, SOCK_STREAM, 0));
        if (fd_ < 0) fail("socket", errno, endpoint_);
        const sockaddr_un address = address_of(endpoint_);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the socket API takes sockaddr* (§C2.5)
        if (bind(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) fail("listen", errno, endpoint_);
        owns_ = true;
        if (::listen(fd_, 511) != 0) fail("listen", errno, endpoint_);
        chmod(endpoint_.c_str(), 0600);
    }
    ~SocketListener() override {
        release();
        ::close(stop_pipe_[0]);
        ::close(stop_pipe_[1]);
    }

    std::unique_ptr<Stream> accept() override {
        while (!stopped_) {
            pollfd fds[2] = {{fd_, POLLIN, 0}, {stop_pipe_[0], POLLIN, 0}};
            if (poll(fds, 2, -1) < 0) {
                if (errno == EINTR) continue;
                fail("poll", errno, endpoint_);
            }
            if (fds[1].revents != 0) return nullptr;
            const int client = kept_here(::accept(fd_, nullptr, nullptr));
            if (client < 0) {
                if (errno == EINTR || errno == EAGAIN || errno == ECONNABORTED) continue;
                fail("accept", errno, endpoint_);
            }
            fcntl(client, F_SETFL, fcntl(client, F_GETFL) | O_NONBLOCK);
            return std::make_unique<SocketStream>(client, stop_pipe_[0]);
        }
        return nullptr;
    }

    void stop() override {
        if (stopped_.exchange(true)) return;
        const char byte = 1;
        [[maybe_unused]] const ssize_t written = ::write(stop_pipe_[1], &byte, 1);
    }

    void release() override {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        if (owns_) {
            unlink(endpoint_.c_str());
            owns_ = false;
        }
    }

private:
    std::string endpoint_;
    int fd_ = -1;
    int stop_pipe_[2] = {-1, -1};
    bool owns_ = false;
    std::atomic<bool> stopped_{false};
};

} // namespace

std::unique_ptr<Listener> listen_endpoint(const std::string& endpoint) {
    return std::make_unique<SocketListener>(endpoint);
}

} // namespace excubitor::supervisor
#endif
