// Domain: http-api
#include "common/env.hpp"
#include <lapilli/url.hpp>
#include "backend/http_relay.hpp"
#include "backend/browser_guard.hpp"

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
#include <thread>

#ifdef _WIN32
#include <winsock2.h>
#else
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

void set_receive_timeout(tcp::socket& socket, std::chrono::milliseconds timeout) {
#ifdef _WIN32
    const DWORD value = static_cast<DWORD>(timeout.count());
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
void set_answer_headers(Response& response, const std::string& content_type, bool vault_page, const HeaderList& headers) {
    response.set(http::field::content_type, content_type);
    response.set(http::field::cache_control, "no-store");
    if (content_type.starts_with("text/html")) {
        response.set("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; base-uri 'none'; frame-ancestors 'none'");
        response.set("X-Content-Type-Options","nosniff");
        response.set("Referrer-Policy","same-origin");
    }
    if (vault_page && content_type=="text/html; charset=utf-8")
        response.set("Content-Security-Policy", "default-src 'none'; script-src 'self'; connect-src 'self'; style-src 'unsafe-inline'; form-action 'none'; base-uri 'none'; frame-ancestors 'none'");
    for (const auto& [name, value] : headers) {
        const std::string key = lower(name);
        if (key == "cache-control" || key == "content-security-policy") response.set(name, value);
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
                  bool head, bool vault_page=false, const HeaderList& headers = {}) {
    http::response<http::string_body> response{static_cast<http::status>(status), version};
    set_answer_headers(response, content_type, vault_page, headers);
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

} // namespace

bool is_hop_by_hop_header(std::string_view name) {
    const std::string key = lower(name);
    return key == "connection" || key == "keep-alive" || key == "proxy-connection" || key == "proxy-authenticate" ||
           key == "proxy-authorization" || key == "te" || key == "trailer" || key == "transfer-encoding" || key == "upgrade";
}

std::optional<std::string> HttpRequest::header(std::string_view name) const {
    const std::string key = lower(name);
    for (const auto& [field, value] : headers) {
        if (lower(field) == key) return value;
    }
    return std::nullopt;
}

struct Connection {
    tcp::socket client;
    ClientStream stream{client};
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
                const std::size_t limit = std::min(options.body_bytes, options.body_limit(target.substr(0, target.find('?'))));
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

    HttpRequest whole_request(Connection& connection, const http::request<http::string_body>& request, const std::string& target,
                              const std::string& path) const {
        HttpRequest whole;
        whole.https = options.tls != nullptr;
        whole.method = std::string(request.method_string());
        whole.target = target;
        whole.path = path;
        if (path.size() < target.size()) whole.query = target.substr(path.size() + 1);
        for (const auto& field : request) whole.headers.emplace_back(std::string(field.name_string()), std::string(field.value()));
        whole.body = request.body();
        beast::error_code ec;
        const auto remote = connection.client.remote_endpoint(ec);
        if (!ec) whole.remote_address = remote.address().to_string();
        whole.connected = [this, &connection] { return !stopping && !peer_closed(connection.client); };
        return whole;
    }

    /** Sends an answer; false when the connection must close. */
    bool write_answer(Connection& connection, LocalResponse& answer, unsigned version, bool keep_alive, bool head, bool vault_page) {
        bool sent = false;
        bool keep = keep_alive;
        if (!answer.stream) {
            sent = write_simple(connection.stream, answer.status, answer.content_type, std::move(answer.body), version, keep_alive, head,
                                vault_page, answer.headers);
        } else {
            // HTTP/1.0 has no chunks: the body ends with the connection.
            const bool chunked = version >= 11;
            keep = keep_alive && chunked;
            http::response<http::empty_body> response{static_cast<http::status>(answer.status), version};
            set_answer_headers(response, answer.content_type, vault_page, answer.headers);
            response.keep_alive(keep);
            if (chunked) response.chunked(true);
            http::response_serializer<http::empty_body> serializer{response};
            beast::error_code ec;
            http::write_header(connection.stream, serializer, ec);
            if (!ec && head) {
                sent = true;
            } else if (!ec) {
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
        // This is the local management listener, never the workload ingress.
        // No peer forwarding or self-asserted Cc identity on this socket.
        const bool service_post = request.method()==http::verb::post &&
            ((path.starts_with("/api/v1/services/") && path.ends_with("/control")) ||
             path.starts_with("/ui/service/"));
        // What this machine's own screen asks for is another matter: `routes` answers it, behind the browser boundary below.
        const bool own_request = path=="/api/v1/operations" || (path.starts_with("/api/v1/peers/") && path.ends_with("/operations"));
        const bool answered_here = options.routes && options.routes_take && options.routes_take("POST", path);
        if (request.method()==http::verb::post &&
            (path=="/api/v1/federation/operations" || (own_request && !answered_here))) {
            write_simple(connection.stream,403,"application/json",R"({"error":"denied"})",request.version(),false,false);
            return false;
        }
        // A proxy must never strip browser or authorization context on a
        // caller's instruction. Internal child credentials are never public.
        for (const auto& field : request.base()) {
            if (lower(field.name_string()) == "x-excubitor-native-token") {
                write_simple(connection.stream, 404, "application/json", R"({"error":"not_found"})",
                             request.version(), false, head);
                return false;
            }
            if (field.name() != http::field::connection) continue;
            for (const auto& name : connection_tokens(field.value())) {
                if (name == "host" || name == "origin" || name == "sec-fetch-site" || name == "authorization" ||
                    name == "content-type" || name == "cookie" || name == "forwarded" || name.starts_with("x-forwarded-") ||
                    name.starts_with("cf-") || name.starts_with("x-excubitor-")) {
                    write_simple(connection.stream, 400, "application/json", R"({"error":"invalid_connection"})",
                                 request.version(), false, head);
                    return false;
                }
            }
        }

        if (options.local) {
            LocalRequest local{std::string(request.method_string()), target, path};
            local.listener_port=connection.client.local_endpoint().port();
            if (options.host=="127.0.0.1") {
                beast::error_code peer_error;
                const auto peer=connection.client.remote_endpoint(peer_error);
                local.verified_loopback=!peer_error && peer.address()==asio::ip::address_v4::loopback();
            }
            {
                local.has_body = !request.body().empty();
                if (local.method=="PUT" && path=="/api/v1/daily-update") local.daily_body=request.body();
                if ((local.method=="PUT" && path.starts_with("/api/v1/aws-compute/targets/")) ||
                    (local.method=="POST" && path=="/api/v1/aws-compute/jobs"))
                    local.compute_body=request.body();
                if (local.method=="POST" && path.starts_with("/api/v1/pg-backup/restore/") && path.ends_with("/step"))
                    local.restore_body=request.body();
                bool media_seen = false, assertion_seen = false;
                for (const auto& field : request.base()) {
                    const auto name = lower(field.name_string());
                    if (service_post && name=="x-excubitor-actor") {
                        const auto actor=lower(field.value());
                        if (actor=="cc" || actor=="concordia" || actor.starts_with("cc:"))
                            local.ambiguous=true; // reserved for verified workload attribution
                    }
                    if (service_post && (name=="authorization" || name=="proxy-authorization" ||
                        name=="x-real-ip" || name.starts_with("x-cc-") ||
                        (name.starts_with("x-excubitor-") && name!="x-excubitor-actor")))
                        local.proxied=true;
                    // Local MCP has no credential verifier. Never reinterpret an
                    // authenticated or cookie-bearing request as a local client.
                    if (options.isolated_mcp && path=="/mcp" && local.method=="POST" &&
                        (name=="authorization" || name=="proxy-authorization" || name=="cookie"))
                        local.ambiguous=true;
                    if (name == "forwarded" || name.starts_with("x-forwarded-") || name.starts_with("cf-"))
                        local.proxied = true;
                    if (name == "cf-access-jwt-assertion") {
                        if (assertion_seen) local.ambiguous = true;
                        assertion_seen = true;
                    }
                    if (name == "content-type") {
                        if (media_seen) local.ambiguous = true;
                        media_seen = true;
                        std::string_view media = field.value();
                        media = media.substr(0, media.find(';'));
                        while (!media.empty() && (media.back() == ' ' || media.back() == '\t')) media.remove_suffix(1);
                        local.json_media = lower(media) == "application/json";
                        if (local.method=="POST" && target=="/ui/daily/save" &&
                            lower(media)=="application/x-www-form-urlencoded")
                            local.daily_body=request.body();
                    }
                    auto* dest = name == "host" ? &local.host : name == "origin" ? &local.origin :
                                 name == "sec-fetch-site" ? &local.fetch_site : nullptr;
                    if (!dest) continue;
                    if (*dest) local.ambiguous = true;
                    else *dest = std::string(field.value());
                }
            }
            if (options.port && local.host && canonical_loopback(*local.host)) {
                // Browser URL serialization omits the standard HTTP port.
                const auto suffix = ":" + std::to_string(local.listener_port);
                const bool bare=*local.host=="localhost" || *local.host=="127.0.0.1" || *local.host=="[::1]";
                if (bare ? std::to_string(local.listener_port)!=lapilli::url::default_port("http:") : !local.host->ends_with(suffix)) {
                    write_simple(connection.stream,403,"application/json",R"({"error":"invalid_host"})",request.version(),false,head);
                    return false;
                }
            }
            std::optional<LocalResponse> answer;
            const bool taken = options.routes && options.routes_take && options.routes_take(local.method, path);
            if (taken) {
                answer = local.proxied || local.ambiguous ? LocalResponse{403,"application/json",R"({"error":"denied"})"}
                                                          : browser_rejection(browser_gate(local,false));
            } else try {
                const bool restricted=options.settings && !options.isolated_mcp &&
                    excubitor::env::get("EXCUBITOR_RESTRICTED")=="1";
                if (options.settings && (path=="/api/v1/settings" || path=="/ui/vault" || path=="/ui/vault.js" ||
                    (!options.isolated_mcp && (path=="/mcp" || path=="/health") && restricted))) {
                    std::string_view grant;
                    bool seen=false;
                    for (const auto& field:request.base()) {
                        auto name=lower(field.name_string());
                        if (name=="authorization") {
                            std::string_view header(field.value().data(),field.value().size());
                            if (seen || !header.starts_with("Bearer ")) local.ambiguous=true;
                            else grant=header.substr(7);
                            seen=true;
                        }
                        if (name=="cookie" || name=="proxy-authorization" || name=="x-real-ip" ||
                            name.starts_with("x-excubitor-") || name.starts_with("x-cc-")) local.ambiguous=true;
                    }
                    if (options.access_guard || !local.verified_loopback || local.proxied ||
                        local.ambiguous || local.target!=local.path || browser_gate(local,false)!=BrowserGate::local)
                        answer=LocalResponse{403,"application/json",R"({"error":"denied"})"};
                    else answer=options.settings(local,request.body(),grant);
                } else answer = options.local(local);
                if (!answer && options.isolated_control && !options.access_guard &&
                    options.host=="127.0.0.1" && path.starts_with("/api/v1/services/") && path.ends_with("/control")) {
                    std::optional<std::string> actor;
                    for (const auto& field : request.base()) {
                        if (lower(field.name_string())!="x-excubitor-actor") continue;
                        if (actor) local.ambiguous=true;
                        else actor=std::string(field.value());
                    }
                    answer=options.isolated_control(local,request.body(),std::move(actor));
                }
                if (!answer && options.access_guard && guarded_path(path)) {
                    answer = options.access_guard(local, request.base()["cf-access-jwt-assertion"]);
                }
                if (!answer && options.isolated_mcp && path=="/mcp") {
                    if (options.host!="127.0.0.1" || local.proxied ||
                        local.target!="/mcp" || browser_gate(local,false)!=BrowserGate::local) {
                        answer=LocalResponse{403,"application/json",R"({"error":"forbidden"})"};
                    } else {
                        // Require both explicit media types. Wildcards and
                        // parameterized ranges are outside this isolated subset.
                        bool json=false,sse=false;
                        for (const auto& field:request.base()) {
                            if (field.name()!=http::field::accept) continue;
                            std::string_view rest=field.value();
                            while (!rest.empty()) {
                                const auto comma=rest.find(',');
                                auto item=rest.substr(0,comma);
                                while (!item.empty() && (item.front()==' ' || item.front()=='\t')) item.remove_prefix(1);
                                while (!item.empty() && (item.back()==' ' || item.back()=='\t')) item.remove_suffix(1);
                                json |= lower(item)=="application/json";
                                sse |= lower(item)=="text/event-stream";
                                if (comma==std::string_view::npos) break;
                                rest.remove_prefix(comma+1);
                            }
                        }
                        answer=options.isolated_mcp(local,request.body(),json && sse);
                    }
                }
                if (!answer && options.monitor_read && options.host == "127.0.0.1")
                    answer = options.monitor_read(local);
            } catch (...) {
                write_simple(connection.stream, 500, "application/json; charset=utf-8", R"({"error":"internal_server_error"})",
                             request.version(), request.keep_alive(), head);
                return true;
            }
            if (answer) {
                return write_answer(connection, *answer, request.version(), request.keep_alive(), head,
                                    options.settings && path=="/ui/vault");
            }
        }
        if (options.routes) {
            std::optional<LocalResponse> answer;
            try {
                answer = options.routes(whole_request(connection, request, target, path));
            } catch (...) {
                write_simple(connection.stream, 500, "application/json; charset=utf-8", R"({"error":"internal_server_error"})",
                             request.version(), request.keep_alive(), head);
                return true;
            }
            if (answer) return write_answer(connection, *answer, request.version(), request.keep_alive(), head, false);
        }
        write_simple(connection.stream, 501, "application/json",
                     R"({"error":"not_implemented"})",request.version(),request.keep_alive(),head);
        return true;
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
#ifdef __linux__
    // close alone leaves a blocking accept alive on Linux, preventing child-exit recovery.
    if (impl_->acceptor.is_open()) ::shutdown(impl_->acceptor.native_handle(), SHUT_RDWR);
#endif
    impl_->acceptor.close(ec);
    if (impl_->accept_thread.joinable()) impl_->accept_thread.join();
    std::list<std::shared_ptr<Connection>> all;
    {
        std::lock_guard lock(impl_->mutex);
        all = impl_->connections;
        impl_->connections.clear();
    }
    for (auto& connection : all) {
        hard_shutdown(connection->client);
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
