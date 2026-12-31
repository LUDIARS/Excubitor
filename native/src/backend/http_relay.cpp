// Domain: http-api
#include "common/env.hpp"
#include <lapilli/url.hpp>
#include "backend/http_relay.hpp"
#include "backend/browser_guard.hpp"

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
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

template <class Stream>
void write_simple(Stream& stream, int status, const std::string& content_type, std::string body, unsigned version, bool keep_alive,
                  bool head, bool vault_page=false) {
    http::response<http::string_body> response{static_cast<http::status>(status), version};
    response.set(http::field::content_type, content_type);
    response.set(http::field::cache_control, "no-store");
    if (content_type.starts_with("text/html")) {
        response.set("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; base-uri 'none'; frame-ancestors 'none'");
        response.set("X-Content-Type-Options","nosniff");
        response.set("Referrer-Policy","same-origin");
    }
    if (vault_page && content_type=="text/html; charset=utf-8")
        response.set("Content-Security-Policy", "default-src 'none'; script-src 'self'; connect-src 'self'; style-src 'unsafe-inline'; form-action 'none'; base-uri 'none'; frame-ancestors 'none'");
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
}

} // namespace

bool is_hop_by_hop_header(std::string_view name) {
    const std::string key = lower(name);
    return key == "connection" || key == "keep-alive" || key == "proxy-connection" || key == "proxy-authenticate" ||
           key == "proxy-authorization" || key == "te" || key == "trailer" || key == "transfer-encoding" || key == "upgrade";
}

struct Connection {
    tcp::socket client;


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
                socket.close(ec);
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

    void serve(Connection& connection) {
        set_receive_timeout(connection.client, options.read_timeout);
        beast::flat_buffer buffer;
        while (!stopping) {
            http::request_parser<http::string_body> parser;
            parser.header_limit(static_cast<std::uint32_t>(options.header_bytes));
            parser.body_limit(options.body_bytes);
            beast::error_code ec;
            http::read(connection.client, buffer, parser, ec);
            if (ec == http::error::header_limit) {
                write_simple(connection.client, 431, "text/plain; charset=utf-8", "Request Header Fields Too Large", 11, false, false);
                return;
            }
            if (ec == http::error::body_limit) {
                write_simple(connection.client, 413, "text/plain; charset=utf-8", "Payload Too Large", 11, false, false);
                return;
            }
            if (ec) {
                if (ec != http::error::end_of_stream && ec != asio::error::eof && ec != asio::error::connection_reset &&
                    buffer.size() > 0) {
                    write_simple(connection.client, 400, "text/plain; charset=utf-8", "Bad Request", 11, false, false);
                }
                return;
            }
            auto request = parser.release();
            const bool keep_alive = request.keep_alive();
            if (!handle(connection, request) || !keep_alive) return;
        }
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
        if (request.method()==http::verb::post &&
            (path=="/api/v1/federation/operations" || path=="/api/v1/operations" ||
             (path.starts_with("/api/v1/peers/") && path.ends_with("/operations")))) {
            write_simple(connection.client,403,"application/json",R"({"error":"denied"})",request.version(),false,false);
            return false;
        }
        // A proxy must never strip browser or authorization context on a
        // caller's instruction. Internal child credentials are never public.
        for (const auto& field : request.base()) {
            if (lower(field.name_string()) == "x-excubitor-native-token") {
                write_simple(connection.client, 404, "application/json", R"({"error":"not_found"})",
                             request.version(), false, head);
                return false;
            }
            if (field.name() != http::field::connection) continue;
            for (const auto& name : connection_tokens(field.value())) {
                if (name == "host" || name == "origin" || name == "sec-fetch-site" || name == "authorization" ||
                    name == "content-type" || name == "cookie" || name == "forwarded" || name.starts_with("x-forwarded-") ||
                    name.starts_with("cf-") || name.starts_with("x-excubitor-")) {
                    write_simple(connection.client, 400, "application/json", R"({"error":"invalid_connection"})",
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
                    write_simple(connection.client,403,"application/json",R"({"error":"invalid_host"})",request.version(),false,head);
                    return false;
                }
            }
            std::optional<LocalResponse> answer;
            try {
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
                write_simple(connection.client, 500, "application/json; charset=utf-8", R"({"error":"internal_server_error"})",
                             request.version(), request.keep_alive(), head);
                return true;
            }
            if (answer) {
                write_simple(connection.client, answer->status, answer->content_type, std::move(answer->body), request.version(),
                             request.keep_alive(), head, options.settings && path=="/ui/vault");
                return true;
            }
        }
        write_simple(connection.client, 501, "application/json",
                     R"({"error":"not_implemented"})",request.version(),request.keep_alive(),head);
        return true;
    }
};

RelayServer::RelayServer(RelayOptions options) : impl_(std::make_shared<Impl>(std::move(options))) {}

RelayServer::~RelayServer() { stop(); }

std::uint16_t RelayServer::listen() {
    beast::error_code ec;
    const auto address = asio::ip::make_address(impl_->options.host, ec);
    if (ec) throw std::runtime_error("invalid listen host: " + impl_->options.host);
    const tcp::endpoint endpoint(address, impl_->options.port);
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
