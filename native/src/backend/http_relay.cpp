// Domain: http-api
#include "backend/http_relay.hpp"

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <list>
#include <mutex>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#else
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#endif

namespace excubitor::backend {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = boost::beast::http;
using tcp = asio::ip::tcp;

class TlsIdentity {
public:
    asio::ssl::context context{asio::ssl::context::tls_server};
};

std::shared_ptr<TlsIdentity> load_tls_identity(const std::string& certificate_file, const std::string& key_file) {
    auto identity = std::make_shared<TlsIdentity>();
    beast::error_code ec;
    identity->context.set_options(asio::ssl::context::default_workarounds | asio::ssl::context::no_tlsv1 | asio::ssl::context::no_tlsv1_1, ec);
    if (!ec) identity->context.use_certificate_chain_file(certificate_file, ec);
    if (!ec) identity->context.use_private_key_file(key_file, asio::ssl::context::pem, ec);
    if (ec || SSL_CTX_check_private_key(identity->context.native_handle()) != 1) throw std::runtime_error("unusable TLS certificate or key");
    return identity;
}

namespace {

std::string lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::vector<std::string> connection_tokens(std::string_view value) {
    std::vector<std::string> out;
    std::string token;
    for (const char c : value) {
        if (c == ',') {
            if (!token.empty()) out.push_back(lower(token));
            token.clear();
        } else if (c != ' ' && c != '\t') {
            token += c;
        }
    }
    if (!token.empty()) out.push_back(lower(token));
    return out;
}

/** Drops hop-by-hop fields and the fields the Connection header names. */
template <class Fields>
void strip_hop_by_hop(Fields& fields) {
    std::vector<std::string> named;
    const auto range = fields.equal_range(http::field::connection);
    for (auto it = range.first; it != range.second; ++it) {
        const auto tokens = connection_tokens(std::string_view(it->value().data(), it->value().size()));
        named.insert(named.end(), tokens.begin(), tokens.end());
    }
    std::vector<std::string> drop;
    for (const auto& field : fields) {
        const std::string name = lower(std::string_view(field.name_string().data(), field.name_string().size()));
        if (is_hop_by_hop_header(name) || std::find(named.begin(), named.end(), name) != named.end()) drop.push_back(name);
    }
    for (const auto& name : drop) fields.erase(name);
}

/** What only this process says to the Node backend (its token, the caller it checked) never comes from outside. */
template <class Fields>
void drop_native_headers(Fields& fields) {
    std::vector<std::string> drop;
    for (const auto& field : fields) {
        std::string name = lower(std::string_view(field.name_string().data(), field.name_string().size()));
        if (name.starts_with("x-excubitor-native-")) drop.push_back(std::move(name));
    }
    for (const auto& name : drop) fields.erase(name);
}

void set_receive_timeout(tcp::socket& socket, std::chrono::milliseconds timeout) {
#ifdef _WIN32
    const DWORD value = static_cast<DWORD>(timeout.count());
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Winsock takes the option as char* (§C2.5)
    setsockopt(socket.native_handle(), SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&value), sizeof value);
#else
    timeval value{};
    value.tv_sec = static_cast<time_t>(timeout.count() / 1000);
    value.tv_usec = static_cast<suseconds_t>((timeout.count() % 1000) * 1000);
    setsockopt(socket.native_handle(), SOL_SOCKET, SO_RCVTIMEO, &value, sizeof value);
#endif
}

void hard_shutdown(tcp::socket& socket) {
#ifdef _WIN32
    ::shutdown(socket.native_handle(), SD_BOTH);
#else
    ::shutdown(socket.native_handle(), SHUT_RDWR);
#endif
}

template <class Response>
void set_local_headers(Response& response, const std::string& content_type, const HeaderList& headers) {
    response.set(http::field::content_type, content_type);
    response.set(http::field::cache_control, "no-store");
    for (const auto& [name, value] : headers) {
        if (lower(name) == "cache-control") response.set(name, value);
        else response.insert(name, value);
    }
}

/** One client's connection, plain or TLS, as Beast reads and writes it. */
class ClientStream {
public:
    explicit ClientStream(tcp::socket& socket) : socket_(socket) {}
    /** False when the client does not finish the handshake. */
    bool handshake(TlsIdentity& identity) {
        tls_ = std::make_unique<asio::ssl::stream<tcp::socket&>>(socket_, identity.context);
        beast::error_code ec;
        tls_->handshake(asio::ssl::stream_base::server, ec);
        return !ec;
    }
    template <class Buffers>
    std::size_t read_some(const Buffers& buffers, beast::error_code& ec) {
        return tls_ ? tls_->read_some(buffers, ec) : socket_.read_some(buffers, ec);
    }
    template <class Buffers>
    std::size_t read_some(const Buffers& buffers) {
        return tls_ ? tls_->read_some(buffers) : socket_.read_some(buffers);
    }
    template <class Buffers>
    std::size_t write_some(const Buffers& buffers, beast::error_code& ec) {
        return tls_ ? tls_->write_some(buffers, ec) : socket_.write_some(buffers, ec);
    }
    template <class Buffers>
    std::size_t write_some(const Buffers& buffers) {
        return tls_ ? tls_->write_some(buffers) : socket_.write_some(buffers);
    }

private:
    tcp::socket& socket_;
    std::unique_ptr<asio::ssl::stream<tcp::socket&>> tls_;
};

/** False when the response could not be sent. */
template <class Stream>
bool write_simple(Stream& stream, int status, const std::string& content_type, std::string body, unsigned version, bool keep_alive,
                  bool head, const HeaderList& headers = {}) {
    http::response<http::string_body> response{static_cast<http::status>(status), version};
    set_local_headers(response, content_type, headers);
    response.keep_alive(keep_alive);
    response.body() = std::move(body);
    response.prepare_payload();
    beast::error_code ec;
    if (head) {
        http::response_serializer<http::string_body> serializer{response};
        http::write_header(stream, serializer, ec);
    } else {
        http::write(stream, response, ec);
    }
    return !ec;
}

/** True when the peer closed (or broke) the connection; pending bytes stay unread. */
bool peer_closed(tcp::socket& socket) {
    beast::error_code ec;
    beast::error_code ignored;
    char byte = 0;
    socket.non_blocking(true, ec);
    if (ec) return true;
    const std::size_t got = socket.receive(asio::buffer(&byte, 1), tcp::socket::message_peek, ec);
    socket.non_blocking(false, ignored);
    if (ec) return ec != asio::error::would_block && ec != asio::error::try_again;
    return got == 0;
}

class SocketStreamWriter final : public StreamWriter {
public:
    SocketStreamWriter(tcp::socket& socket, ClientStream& stream, const std::atomic<bool>& stopping, bool chunked)
        : socket_(socket), stream_(stream), stopping_(stopping), chunked_(chunked) {}

    bool write(std::string_view piece) override {
        if (failed_ || stopping_) return false;
        if (piece.empty()) return true;  // an empty chunk would end the body
        beast::error_code ec;
        const asio::const_buffer data(piece.data(), piece.size());
        if (chunked_) asio::write(stream_, http::make_chunk(data), ec);
        else asio::write(stream_, data, ec);
        failed_ = static_cast<bool>(ec);
        return !failed_;
    }
    bool open() override {
        if (!failed_ && !stopping_ && peer_closed(socket_)) failed_ = true;
        return !failed_ && !stopping_;
    }
    /** Ends the body; false when it was not delivered whole. */
    bool finish() {
        if (failed_ || stopping_) return false;
        beast::error_code ec;
        if (chunked_) asio::write(stream_, http::make_chunk_last(), ec);
        return !ec;
    }

private:
    tcp::socket& socket_;
    ClientStream& stream_;
    const std::atomic<bool>& stopping_;
    bool chunked_;
    bool failed_ = false;
};

std::string json_error(const std::string& error, const std::string& message) {
    std::string out = "{\"error\":\"" + error + "\",\"message\":\"";
    for (const char c : message) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) < 0x20) continue;
        out += c;
    }
    return out + "\"}";
}

} // namespace

bool is_hop_by_hop_header(std::string_view name) {
    const std::string key = lower(name);
    return key == "connection" || key == "keep-alive" || key == "proxy-connection" || key == "proxy-authenticate" ||
           key == "proxy-authorization" || key == "te" || key == "trailer" || key == "transfer-encoding" || key == "upgrade";
}

std::optional<std::string> LocalRequest::header(std::string_view name) const {
    const std::string key = lower(name);
    for (const auto& [field, value] : headers) {
        if (lower(field) == key) return value;
    }
    return std::nullopt;
}

struct Connection {
    tcp::socket client;
    ClientStream stream{client};
    std::mutex upstream_mutex;
    tcp::socket* upstream = nullptr;
    std::thread thread;
    std::atomic<bool> done{false};

    explicit Connection(tcp::socket socket) : client(std::move(socket)) {}
};

struct RelayServer::Impl : std::enable_shared_from_this<RelayServer::Impl> {
    RelayOptions options;
    asio::io_context io;
    tcp::acceptor acceptor{io};
    std::thread accept_thread;
    std::atomic<bool> stopping{false};
    mutable std::mutex mutex;
    std::list<std::shared_ptr<Connection>> connections;

    explicit Impl(RelayOptions opts) : options(std::move(opts)) {}

    void reap_finished() {
        std::list<std::shared_ptr<Connection>> finished;
        {
            std::lock_guard lock(mutex);
            for (auto it = connections.begin(); it != connections.end();) {
                if ((*it)->done) {
                    finished.push_back(*it);
                    it = connections.erase(it);
                } else {
                    ++it;
                }
            }
        }
        for (auto& connection : finished) {
            if (connection->thread.joinable()) connection->thread.join();
        }
    }

    void accept_loop() {
        while (!stopping) {
            beast::error_code ec;
            tcp::socket socket{io};
#ifndef _WIN32
            // close() does not wake an accept() blocked on another thread here (Linux), so wait with a
            // deadline and look at `stopping` in between. stop() closes the acceptor after the join.
            pollfd entry{acceptor.native_handle(), POLLIN, 0};
            if (::poll(&entry, 1, 200) <= 0) continue;
#endif
            acceptor.accept(socket, ec);
            if (ec) {
                if (stopping) return;
                continue;
            }
            reap_finished();
            std::lock_guard lock(mutex);
            if (connections.size() >= options.max_connections) {
                refuse(socket);
                continue;
            }
            auto connection = std::make_shared<Connection>(std::move(socket));
            connections.push_back(connection);
            auto self = shared_from_this();
            connection->thread = std::thread([self, connection] {
                self->serve(*connection);
                beast::error_code ignored;
                connection->client.shutdown(tcp::socket::shutdown_both, ignored);
                connection->client.close(ignored);
                connection->done = true;
            });
        }
    }

    /** One too many: says so and closes, without waiting for the client. Over TLS there is nothing it could read yet. */
    void refuse(tcp::socket& socket) const {
        beast::error_code ec;
        socket.non_blocking(true, ec);
        if (!options.tls && !ec) {
            static constexpr std::string_view kBody = R"({"error":"too_many_connections"})";
            const std::string answer = "HTTP/1.1 503 Service Unavailable\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nRetry-After: 1\r\nConnection: close\r\nContent-Length: " +
                                       std::to_string(kBody.size()) + "\r\n\r\n" + std::string(kBody);
            (void)socket.write_some(asio::buffer(answer), ec);
            (void)socket.shutdown(tcp::socket::shutdown_send, ec);
            // What the client sent and nobody read would turn the close into a reset, which can take the answer with it.
            char unread[4096];
            (void)socket.read_some(asio::buffer(unread), ec);
        }
        socket.close(ec);
    }

    void serve(Connection& connection) {
        set_receive_timeout(connection.client, options.read_timeout);
        if (options.tls && !connection.stream.handshake(*options.tls)) return;
        beast::flat_buffer buffer;
        while (!stopping) {
            http::request_parser<http::string_body> parser;
            parser.header_limit(static_cast<std::uint32_t>(options.header_bytes));
            parser.body_limit(options.body_bytes);
            beast::error_code ec;
            http::read_header(connection.stream, buffer, parser, ec);
            if (!ec && options.body_limit) {
                const std::string target(parser.get().target());
                const std::size_t limit = options.body_limit(target.substr(0, target.find('?')));
                parser.body_limit(limit);
                if (parser.content_length().value_or(0) > limit) ec = http::error::body_limit;
            }
            if (!ec) http::read(connection.stream, buffer, parser, ec);
            if (ec == http::error::header_limit) {
                write_simple(connection.stream, 431, "text/plain; charset=utf-8", "Request Header Fields Too Large", 11, false, false);
                return;
            }
            if (ec == http::error::body_limit) {
                write_simple(connection.stream, 413, "text/plain; charset=utf-8", "Payload Too Large", 11, false, false);
                return;
            }
            if (ec) {
                if (ec != http::error::end_of_stream && ec != asio::error::eof && ec != asio::error::connection_reset &&
                    buffer.size() > 0) {
                    write_simple(connection.stream, 400, "text/plain; charset=utf-8", "Bad Request", 11, false, false);
                }
                return;
            }
            auto request = parser.release();
            const bool keep_alive = request.keep_alive();
            if (!handle(connection, request) || !keep_alive) return;
        }
    }

    LocalRequest local_request(Connection& connection, const http::request<http::string_body>& request,
                               const std::string& target, const std::string& path) const {
        LocalRequest local;
        local.https = options.tls != nullptr;
        local.method = std::string(request.method_string());
        local.target = target;
        local.path = path;
        if (path.size() < target.size()) local.query = target.substr(path.size() + 1);
        for (const auto& field : request) {
            local.headers.emplace_back(std::string(field.name_string()), std::string(field.value()));
        }
        local.body = request.body();
        beast::error_code ec;
        const auto remote = connection.client.remote_endpoint(ec);
        if (!ec) local.remote_address = remote.address().to_string();
        return local;
    }

    /** Sends an answer of the C++ side; false when the connection must close. */
    bool write_local(Connection& connection, LocalResponse& answer, unsigned version, bool keep_alive, bool head) {
        bool sent = false;
        bool keep = keep_alive;
        if (!answer.stream) {
            sent = write_simple(connection.stream, answer.status, answer.content_type, std::move(answer.body), version, keep_alive, head,
                                answer.headers);
        } else {
            // HTTP/1.0 has no chunks: the body ends with the connection.
            const bool chunked = version >= 11;
            keep = keep_alive && chunked;
            http::response<http::empty_body> response{static_cast<http::status>(answer.status), version};
            set_local_headers(response, answer.content_type, answer.headers);
            response.keep_alive(keep);
            if (chunked) response.chunked(true);
            http::response_serializer<http::empty_body> serializer{response};
            beast::error_code ec;
            http::write_header(connection.stream, serializer, ec);
            if (ec) return false;
            if (head) {
                sent = true;
            } else {
                SocketStreamWriter writer(connection.client, connection.stream, stopping, chunked);
                answer.stream(writer);
                sent = writer.finish();
            }
        }
        if (answer.after) answer.after(sent);
        return keep && sent;
    }

    /** One request; false when the connection must close. */
    bool handle(Connection& connection, http::request<http::string_body>& request) {
        const bool head = request.method() == http::verb::head;
        const std::string target(request.target());
        const std::string path = target.substr(0, target.find('?'));
        drop_native_headers(request);
        if (options.local) {
            LocalRequest local = local_request(connection, request, target, path);
            local.connected = [this, &connection] { return !stopping && !peer_closed(connection.client); };
            std::optional<LocalResponse> answer;
            try {
                answer = options.local(local);
            } catch (const std::exception& error) {
                write_simple(connection.stream, 500, "application/json", json_error("internal_server_error", error.what()),
                             request.version(), request.keep_alive(), head);
                return true;
            }
            if (answer) return write_local(connection, *answer, request.version(), request.keep_alive(), head);
        }
        const std::uint16_t port = options.upstream_port ? options.upstream_port() : 0;
        if (port == 0) {
            write_simple(connection.stream, 502, "application/json",
                         json_error("node_backend_unavailable", "the Node backend is not running"), request.version(), request.keep_alive(),
                         head);
            return true;
        }
        tcp::socket upstream{io};
        beast::error_code ec;
        upstream.connect(tcp::endpoint(asio::ip::make_address_v4("127.0.0.1"), port), ec);
        if (ec) {
            write_simple(connection.stream, 502, "application/json",
                         json_error("node_backend_unavailable", ec.message()), request.version(), request.keep_alive(), head);
            return true;
        }
        {
            std::lock_guard lock(connection.upstream_mutex);
            connection.upstream = &upstream;
        }
        const bool keep = relay(connection, upstream, request, head);
        {
            std::lock_guard lock(connection.upstream_mutex);
            connection.upstream = nullptr;
        }
        upstream.close(ec);
        return keep;
    }

    bool relay(Connection& connection, tcp::socket& upstream, http::request<http::string_body>& request, bool head) {
        const unsigned client_version = request.version();
        const bool client_keep_alive = request.keep_alive();
        strip_hop_by_hop(request.base());
        request.erase(http::field::expect);
        request.version(11);
        request.keep_alive(false);
        request.prepare_payload();
        beast::error_code ec;
        http::write(upstream, request, ec);
        if (ec) {
            write_simple(connection.stream, 502, "application/json", json_error("node_backend_unavailable", ec.message()),
                         client_version, client_keep_alive, head);
            return true;
        }

        beast::flat_buffer upstream_buffer;
        http::response_parser<http::buffer_body> parser;
        parser.body_limit(boost::none);
        if (head) parser.skip(true);
        http::read_header(upstream, upstream_buffer, parser, ec);
        if (ec) {
            write_simple(connection.stream, 502, "application/json", json_error("node_backend_unavailable", ec.message()),
                         client_version, client_keep_alive, head);
            return true;
        }
        auto& response = parser.get();
        const bool chunked = response.chunked();
        const bool delimited = chunked || response.has_content_length() || head || response.result_int() == 204 ||
                               response.result_int() == 304 || response.result_int() / 100 == 1;
        strip_hop_by_hop(response.base());
        response.version(client_version);
        // A body ended by closing the connection can only be passed on the same way.
        const bool keep_alive = client_keep_alive && delimited;
        response.keep_alive(keep_alive);
        if (chunked && client_version >= 11) response.chunked(true);
        else if (chunked) response.keep_alive(false);

        http::response_serializer<http::buffer_body> serializer{response};
        char chunk[16 * 1024];
        do {
            if (!parser.is_done()) {
                response.body().data = chunk;
                response.body().size = sizeof chunk;
                http::read_some(upstream, upstream_buffer, parser, ec);
                if (ec == http::error::need_buffer) ec = {};
                if (ec && ec != http::error::partial_message) return false;
                response.body().size = sizeof chunk - response.body().size;
                response.body().more = !parser.is_done() && ec != http::error::partial_message;
                // An empty buffer would go out as the terminating chunk: hand none (need_buffer) instead.
                response.body().data = response.body().size == 0 ? nullptr : chunk;
            } else {
                response.body().data = nullptr;
                response.body().size = 0;
                response.body().more = false;
            }
            http::write(connection.stream, serializer, ec);
            if (ec == http::error::need_buffer) ec = {};
            if (ec) return false;
        } while (!serializer.is_done() && !stopping);
        return keep_alive && !(chunked && client_version < 11);
    }
};

RelayServer::RelayServer(RelayOptions options) : impl_(std::make_shared<Impl>(std::move(options))) {}

RelayServer::~RelayServer() { stop(); }

std::uint16_t RelayServer::listen() {
    beast::error_code ec;
    tcp::endpoint endpoint(asio::ip::make_address(impl_->options.host, ec), impl_->options.port);
    if (ec) {
        tcp::resolver resolver(impl_->io);
        const auto found = resolver.resolve(impl_->options.host, std::to_string(impl_->options.port), tcp::resolver::passive, ec);
        if (ec || found.empty()) throw std::runtime_error("invalid listen host: " + impl_->options.host);
        endpoint = found.begin()->endpoint();
    }
    impl_->acceptor.open(endpoint.protocol(), ec);
    if (!ec) {
#ifdef _WIN32
        // No address reuse on Windows: SO_REUSEADDR would let a second listener take the port.
        impl_->acceptor.set_option(asio::detail::socket_option::boolean<SOL_SOCKET, SO_EXCLUSIVEADDRUSE>(true), ec);
#else
        impl_->acceptor.set_option(tcp::acceptor::reuse_address(true), ec);
#endif
        ec = {};
        impl_->acceptor.bind(endpoint, ec);
    }
    if (!ec) impl_->acceptor.listen(asio::socket_base::max_listen_connections, ec);
    if (ec) {
        beast::error_code ignored;
        impl_->acceptor.close(ignored);
        throw std::runtime_error("listen " + impl_->options.host + ":" + std::to_string(impl_->options.port) + " failed: " + ec.message());
    }
    return impl_->acceptor.local_endpoint().port();
}

void RelayServer::start() {
    auto impl = impl_;
    impl->accept_thread = std::thread([impl] { impl->accept_loop(); });
}

void RelayServer::stop() {
    if (!impl_ || impl_->stopping.exchange(true)) return;
    beast::error_code ec;
#ifdef _WIN32
    impl_->acceptor.close(ec);  // wakes the blocked accept()
#endif
    if (impl_->accept_thread.joinable()) impl_->accept_thread.join();
#ifndef _WIN32
    impl_->acceptor.close(ec);
#endif
    std::list<std::shared_ptr<Connection>> all;
    {
        std::lock_guard lock(impl_->mutex);
        all = impl_->connections;
        impl_->connections.clear();
    }
    for (auto& connection : all) {
        hard_shutdown(connection->client);
        std::lock_guard lock(connection->upstream_mutex);
        if (connection->upstream != nullptr) hard_shutdown(*connection->upstream);
    }
    for (auto& connection : all) {
        if (connection->thread.joinable()) connection->thread.join();
    }
}

std::size_t RelayServer::open_connections() const {
    std::lock_guard lock(impl_->mutex);
    std::size_t open = 0;
    for (const auto& connection : impl_->connections) open += connection->done ? 0 : 1;
    return open;
}

} // namespace excubitor::backend
