// Domain: terminal-connections
#include "terminal/ssh.hpp"

#include "common/narrow.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/text.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>

#include <libssh2.h>

#include <algorithm>
#include <array>
#include <memory>

namespace excubitor::terminal {
namespace {

namespace asio = boost::asio;
using asio::ip::tcp;
using boost::system::error_code;
using Clock = std::chrono::steady_clock;

constexpr std::chrono::seconds kConnectTime{15};
constexpr std::size_t kMostOutput = 256 * 1024;
constexpr std::chrono::milliseconds kLook{500};
/** The order of ssh2 (npm): the key a profile was saved with has to be the one that is shown again. */
constexpr const char* kHostKeys = "ssh-ed25519,ecdsa-sha2-nistp256,ecdsa-sha2-nistp384,ecdsa-sha2-nistp521,rsa-sha2-512,rsa-sha2-256,ssh-rsa";

struct ChannelEnd {
    void operator()(LIBSSH2_CHANNEL* channel) const {
        for (int i = 0; i < 100 && libssh2_channel_free(channel) == LIBSSH2_ERROR_EAGAIN; ++i) {}
    }
};
using Channel = std::unique_ptr<LIBSSH2_CHANNEL, ChannelEnd>;

class Connection {
public:
    struct Limit {
        Clock::time_point at;
        /** What it is called when it has passed. */
        const char* code;
    };

    Connection(std::vector<Limit> limits, std::function<bool()> connected) : limits_(std::move(limits)), connected_(std::move(connected)) {
        static const int ready = libssh2_init(0);
        if (ready != 0) throw std::runtime_error("libssh2 could not be started");
    }
    ~Connection() {
        if (session_ != nullptr) {
            // Still this connection's own descriptor while the session lets go of it.
            error_code ignored;
            socket_.shutdown(tcp::socket::shutdown_both, ignored);
            for (int i = 0; i < 100 && libssh2_session_free(session_) == LIBSSH2_ERROR_EAGAIN; ++i) {}
        }
    }
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    [[nodiscard]] std::string host_key() const {
        const char* hash = libssh2_hostkey_hash(session_, LIBSSH2_HOSTKEY_HASH_SHA256);
        if (hash == nullptr) return "";
        std::string text = lapilli::crypto::base64_encode(std::string_view(hash, 32));
        text.erase(text.find_last_not_of('=') + 1);
        return "SHA256:" + text;
    }
    /** Runs a libssh2 call until it no longer says "again". */
    template <typename Work>
    auto call(const Work& work) {
        while (true) {
            const auto result = work();
            if (result != LIBSSH2_ERROR_EAGAIN) return result;
            wait();
        }
    }
    /** The same for a call that gives a pointer. */
    template <typename Work>
    auto call_for(const Work& work) {
        while (true) {
            const auto result = work();
            if (result != nullptr || libssh2_session_last_errno(session_) != LIBSSH2_ERROR_EAGAIN) return result;
            wait();
        }
    }
    /** Until the server has said something, or can be told something. */
    void wait() {
        const int wanted = libssh2_session_block_directions(session_);
        bool ready = false;
        const auto woken = [&ready](error_code) { ready = true; };
        if ((wanted & LIBSSH2_SESSION_BLOCK_OUTBOUND) != 0) socket_.async_wait(tcp::socket::wait_write, woken);
        if ((wanted & LIBSSH2_SESSION_BLOCK_OUTBOUND) == 0 || (wanted & LIBSSH2_SESSION_BLOCK_INBOUND) != 0) socket_.async_wait(tcp::socket::wait_read, woken);
        try {
            wait_for([&ready] { return ready; });
        } catch (...) {
            settle();
            throw;
        }
        settle();
    }
    /** Connects and agrees on the keys; false when that does not work. */
    bool open(const std::string& address, int port) {
        std::optional<error_code> connected;
        socket_.async_connect(tcp::endpoint(asio::ip::make_address(address), static_cast<asio::ip::port_type>(port)), [&connected](error_code ec) { connected = ec; });
        wait_for([&connected] { return connected.has_value(); });
        if (*connected) return false;
        session_ = libssh2_session_init_ex(nullptr, nullptr, nullptr, nullptr);
        if (session_ == nullptr) return false;
        libssh2_session_set_blocking(session_, 0);
        (void)libssh2_session_method_pref(session_, LIBSSH2_METHOD_HOSTKEY, kHostKeys);
        return call([this] { return libssh2_session_handshake(session_, static_cast<libssh2_socket_t>(socket_.native_handle())); }) == 0;
    }
    /** From here on this limit no longer counts. */
    void drop_limit(const char* code) {
        std::erase_if(limits_, [code](const Limit& limit) { return std::string_view(limit.code) == code; });
    }
    [[nodiscard]] LIBSSH2_SESSION* session() const { return session_; }

private:
    template <typename Done>
    void wait_for(const Done& done) {
        while (!done()) {
            const auto now = Clock::now();
            auto until = now + kLook;
            for (const Limit& limit : limits_) {
                if (now >= limit.at) throw TerminalError(limit.code);
                until = std::min(until, limit.at);
            }
            if (connected_ && !connected_()) throw TerminalError("aborted");
            io_.restart();
            io_.run_one_until(until);
        }
    }
    /** Nothing may be left that writes into a frame that is gone. */
    void settle() {
        error_code ignored;
        socket_.cancel(ignored);
        io_.restart();
        io_.run();
    }

    std::vector<Limit> limits_;
    std::function<bool()> connected_;
    asio::io_context io_;
    tcp::socket socket_{io_};
    LIBSSH2_SESSION* session_ = nullptr;
};

bool sign_in(Connection& connection, const Credentials& given, bool by_password) {
    const std::string& user = *given.username;
    return connection.call([&] {
        if (by_password) {
            return libssh2_userauth_password_ex(connection.session(), user.data(), narrow<unsigned int>(user.size()), given.password->data(),
                                                narrow<unsigned int>(given.password->size()), nullptr);
        }
        return libssh2_userauth_publickey_frommemory(connection.session(), user.data(), user.size(), nullptr, 0, given.private_key->data(),
                                                     given.private_key->size(), given.passphrase ? given.passphrase->c_str() : nullptr);
    }) == 0;
}

/** Everything one stream has now; false at an error. */
bool drain(LIBSSH2_CHANNEL* channel, int stream, std::string& into, std::size_t& total) {
    std::array<char, 16384> chunk{};
    while (true) {
        const auto size = libssh2_channel_read_ex(channel, stream, chunk.data(), chunk.size());
        if (size == LIBSSH2_ERROR_EAGAIN || size == 0) return true;
        if (size < 0) return false;
        total += static_cast<std::size_t>(size);
        if (total > kMostOutput) throw TerminalError("output_limit");
        into.append(chunk.data(), static_cast<std::size_t>(size));
    }
}

std::optional<std::string> signal_of(LIBSSH2_SESSION* session, LIBSSH2_CHANNEL* channel) {
    char* name = nullptr;
    std::size_t length = 0;
    if (libssh2_channel_get_exit_signal(channel, &name, &length, nullptr, nullptr, nullptr, nullptr) != 0 || name == nullptr) return std::nullopt;
    std::string out = "SIG" + std::string(name, length);
    libssh2_free(session, name);
    return out;
}

} // namespace

Json CommandResult::to_json() const {
    Json out = Json::object();
    out["stdout"] = lapilli::text::sanitize_utf8(this->out);
    out["stderr"] = lapilli::text::sanitize_utf8(err);
    out["exitCode"] = exit_code ? Json(*exit_code) : Json(nullptr);
    out["signal"] = signal ? Json(*signal) : Json(nullptr);
    return out;
}

std::string read_host_key(const std::string& address, int port) {
    try {
        Connection connection({{Clock::now() + kConnectTime, "host_key_probe_failed"}}, {});
        std::string key = connection.open(address, port) ? connection.host_key() : "";
        if (!key.empty()) return key;
    } catch (const std::exception&) {
        // What went wrong is not told: it could hold something of the server's.
    }
    throw TerminalError("host_key_probe_failed");
}

CommandResult run_command(const std::string& address, const Profile& profile, const Credentials& credentials, const std::string& command,
                          std::chrono::milliseconds timeout, const std::function<bool()>& connected) {
    constexpr const char* kNotReached = "ssh_connection_failed";
    const auto started = Clock::now();
    std::vector<Connection::Limit> limits{{started + timeout, "command_timeout"}};
    if (timeout > kConnectTime) limits.push_back({started + kConnectTime, kNotReached});
    Connection connection(std::move(limits), connected);
    if (!connection.open(address, profile.target.port)) throw TerminalError(kNotReached);
    if (connection.host_key() != profile.host_key) throw TerminalError("host_key_changed");
    if (!sign_in(connection, credentials, profile.target.auth == "password")) throw TerminalError(kNotReached);
    connection.drop_limit(kNotReached);

    const Channel channel(connection.call_for([&connection] {
        return libssh2_channel_open_ex(connection.session(), "session", sizeof("session") - 1, LIBSSH2_CHANNEL_WINDOW_DEFAULT, LIBSSH2_CHANNEL_PACKET_DEFAULT, nullptr, 0);
    }));
    if (!channel) throw TerminalError("exec_failed");
    const auto ask = [&] {
        return libssh2_channel_process_startup(channel.get(), "exec", sizeof("exec") - 1, command.data(), narrow<unsigned int>(command.size()));
    };
    if (connection.call(ask) != 0) throw TerminalError("exec_failed");
    (void)connection.call([&channel] { return libssh2_channel_send_eof(channel.get()); });

    CommandResult result;
    std::size_t total = 0;
    bool whole = true;
    while (true) {
        whole = drain(channel.get(), 0, result.out, total) && drain(channel.get(), SSH_EXTENDED_DATA_STDERR, result.err, total);
        if (!whole || libssh2_channel_eof(channel.get()) == 1) break;
        connection.wait();
    }
    // The exit status may come after the end of the output.
    if (whole) whole = connection.call([&channel] { return libssh2_channel_wait_closed(channel.get()); }) == 0;
    result.signal = signal_of(connection.session(), channel.get());
    if (!result.signal && libssh2_channel_has_exit_status(channel.get()) == 1) result.exit_code = libssh2_channel_get_exit_status(channel.get());
    if (!result.exit_code && !result.signal) throw TerminalError(whole ? "exit_status_missing" : "connection_closed");
    return result;
}

} // namespace excubitor::terminal
