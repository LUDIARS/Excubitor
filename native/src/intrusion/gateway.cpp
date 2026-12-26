#include "intrusion/gateway.hpp"

#include "intrusion/http_head.hpp"

#include <lapilli/http/tls.hpp>
#include <lapilli/text.hpp>
#include <lapilli/url.hpp>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancel_at.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/connect.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/buffers_to_string.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>

#include <array>
#include <chrono>
#include <condition_variable>
#include <format>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace excubitor::intrusion {
namespace {

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace http = boost::beast::http;
using asio::awaitable;
using asio::ip::tcp;
using boost::system::error_code;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kMostConnections = 1024;
constexpr std::size_t kMostHeaderBytes = 16 * 1024;
constexpr std::size_t kMostTargetBytes = 8192;
constexpr std::chrono::seconds kHeaderTime{15};
constexpr std::chrono::seconds kRequestTime{60};
constexpr std::chrono::seconds kKeepAlive{5};
constexpr std::chrono::seconds kIdle{60};
constexpr std::chrono::seconds kUpgradeTime{15};

/** Ends with operation_aborted at the deadline. */
auto until(Clock::time_point deadline) { return asio::cancel_at(deadline, asio::as_tuple(asio::use_awaitable)); }
auto plain() { return asio::as_tuple(asio::use_awaitable); }

struct Origin {
    bool tls = false;
    std::string host;
    std::uint16_t port = 0;
};

/** A route with what is worked out once. */
struct Entry {
    Route route;
    Origin origin;
    std::vector<netwatch::CidrRange> sources;
};

/** The connection to an origin, plain or TLS. */
class Upstream {
public:
    using executor_type = tcp::socket::executor_type;

    Upstream(asio::io_context& io, asio::ssl::context& tls_context, const Origin& origin) : socket_(io), origin_(origin) {
        if (origin.tls) tls_.emplace(socket_, tls_context);
    }
    executor_type get_executor() { return socket_.get_executor(); }

    /** False when it could not be reached. */
    awaitable<bool> connect(Clock::time_point deadline) {
        tcp::resolver resolver(socket_.get_executor());
        const auto [not_found, addresses] = co_await resolver.async_resolve(origin_.host, std::to_string(origin_.port), until(deadline));
        if (not_found || closed_) co_return false;
        const auto [refused, endpoint] = co_await asio::async_connect(socket_, addresses, until(deadline));
        if (refused || closed_) co_return false;
        error_code ignored;
        socket_.set_option(tcp::no_delay(true), ignored);
        if (!tls_) co_return true;
        tls_->set_verify_callback(asio::ssl::host_name_verification(origin_.host));
        if (!lapilli::http::set_server_name(tls_->native_handle(), origin_.host)) co_return false;
        const auto [ec] = co_await tls_->async_handshake(asio::ssl::stream_base::client, until(deadline));
        co_return !ec && !closed_;
    }
    template <typename Buffers, typename Token>
    auto async_read_some(const Buffers& buffers, Token&& token) {
        return asio::async_initiate<Token, void(error_code, std::size_t)>(
            [this](auto handler, const auto& where) {
                if (tls_) tls_->async_read_some(where, std::move(handler));
                else socket_.async_read_some(where, std::move(handler));
            },
            token, buffers);
    }
    template <typename Buffers, typename Token>
    auto async_write_some(const Buffers& buffers, Token&& token) {
        return asio::async_initiate<Token, void(error_code, std::size_t)>(
            [this](auto handler, const auto& what) {
                if (tls_) tls_->async_write_some(what, std::move(handler));
                else socket_.async_write_some(what, std::move(handler));
            },
            token, buffers);
    }
    void close() {
        closed_ = true;
        error_code ignored;
        socket_.close(ignored);
    }

private:
    tcp::socket socket_;
    Origin origin_;
    std::optional<asio::ssl::stream<tcp::socket&>> tls_;
    bool closed_ = false;
};
using UpstreamPtr = std::shared_ptr<Upstream>;

struct Client {
    explicit Client(tcp::socket accepted) : socket(std::move(accepted)) {}
    tcp::socket socket;
    beast::flat_buffer buffer;
    /** What its request is waiting for. */
    std::weak_ptr<Upstream> upstream;

    void close() {
        error_code ignored;
        socket.close(ignored);
        if (const auto waiting = upstream.lock()) waiting->close();
    }
    awaitable<bool> send(std::string text) {
        const auto [ec, sent] = co_await asio::async_write(socket, asio::buffer(text), until(Clock::now() + kIdle));
        co_return !ec;
    }
};
using ClientPtr = std::shared_ptr<Client>;

using RequestParser = http::request_parser<http::buffer_body>;
using ResponseParser = http::response_parser<http::buffer_body>;

/** One request on its way: its body goes up in a coroutine of its own while the answer is waited for. */
struct Exchange {
    ClientPtr client;
    std::shared_ptr<RequestParser> request;
    UpstreamPtr upstream;
    Clock::time_point request_deadline;
    /** The last time anything moved to or from the origin. */
    Clock::time_point active = Clock::now();
    bool body_sent = false;
    bool answered = false;
};
using ExchangePtr = std::shared_ptr<Exchange>;

template <typename Fields>
HttpHead head_of(const Fields& fields) {
    HeaderFields raw;
    for (const auto& field : fields) raw.emplace_back(std::string(field.name_string()), std::string(field.value()));
    return HttpHead(raw);
}

std::string status_line(int status) {
    const auto known = http::int_to_status(static_cast<unsigned>(status));
    const std::string reason = known == http::status::unknown ? "unknown" : std::string(http::obsolete_reason(known));
    return "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n";
}

std::string date_line() { return std::format("date: {:%a, %d %b %Y %H:%M:%S} GMT\r\n", std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now())); }

/** An answer without a body; the connection ends with it. */
std::string bare_answer(int status, const std::string& more = "cache-control: no-store\r\n") {
    return status_line(status) + more + "connection: close\r\ncontent-length: 0\r\n" + date_line() + "\r\n";
}

bool has_token(const HttpHead& head, std::string_view name, std::string_view token) {
    const std::string* value = head.find(name);
    return value != nullptr && lapilli::text::ascii_lower(*value).find(token) != std::string::npos;
}

/** One piece of a body with the frame it needs; the last one is empty. */
struct Piece {
    Piece(std::string_view data, bool chunked) : size(chunked ? std::format("{:x}\r\n", data.size()) : ""), end(chunked ? "\r\n" : "") {
        buffers = {asio::buffer(size), asio::buffer(data), asio::buffer(end)};
    }
    Piece(const Piece&) = delete;
    Piece& operator=(const Piece&) = delete;
    std::string size;
    std::string end;
    std::array<asio::const_buffer, 3> buffers;
};

/** The next bytes of a body in `chunk`; 0 with is_done() at its end. */
template <typename Stream, typename Parser>
awaitable<std::pair<error_code, std::size_t>> read_body(Stream& stream, beast::flat_buffer& buffer, Parser& parser, std::array<char, 16384>& chunk,
                                                        Clock::time_point deadline) {
    auto& body = parser.get().body();
    body.data = chunk.data();
    body.size = chunk.size();
    auto [ec, size] = co_await http::async_read_some(stream, buffer, parser, until(deadline));
    if (ec == http::error::need_buffer) ec = {};
    co_return std::pair(ec, chunk.size() - body.size);
}

Origin origin_of(const std::string& text) {
    const auto url = lapilli::url::parse(text);
    if (!url) throw std::runtime_error("unsupported origin");
    return {url->protocol == "https:", url->bare_hostname(), url->effective_port()};
}

/** Passes on what comes from one side until it ends. */
template <typename From, typename To>
awaitable<void> pump(From& from, To& to) {
    std::array<char, 16384> chunk{};
    while (true) {
        const auto [ended, size] = co_await from.async_read_some(asio::buffer(chunk), plain());
        if (ended) co_return;
        const auto [broken, sent] = co_await asio::async_write(to, asio::buffer(chunk.data(), size), plain());
        if (broken) co_return;
    }
}

} // namespace

struct Gateway::Impl : std::enable_shared_from_this<Gateway::Impl> {
    explicit Impl(GatewayOptions given) : options(std::move(given)) {
        lapilli::http::configure_client_tls(tls.native_handle());
        for (const Route& route : options.config.routes) {
            entries[route.key()] = {route, origin_of(route.origin), route.foreign_sources ? compile_ranges(route.foreign_sources->cidrs) : std::vector<netwatch::CidrRange>{}};
        }
    }

    GatewayOptions options;
    std::map<std::string, Entry> entries;
    asio::ssl::context tls{asio::ssl::context::tls_client};
    asio::io_context io{1};
    tcp::acceptor acceptor{io};
    std::set<ClientPtr> clients;
    int bound_port = 0;
    std::thread thread;
    std::mutex mutex;
    std::condition_variable wake;
    bool finished = false;

    void open();
    awaitable<void> accept();
    awaitable<void> serve(ClientPtr client);
    /** False when the connection must end. */
    awaitable<bool> handle(ClientPtr client, std::shared_ptr<RequestParser> parser, Clock::time_point started);
    awaitable<bool> proxy(ExchangePtr exchange, Access access, HttpHead head);
    awaitable<void> send_body(ExchangePtr exchange, bool chunked);
    awaitable<bool> relay_answer(ExchangePtr exchange, ResponseParser& answer, beast::flat_buffer& buffer);
    awaitable<void> upgrade(ClientPtr client, Origin origin, Access access, std::string request);
    awaitable<void> tunnel(ClientPtr client, UpstreamPtr upstream);
    /** The next head of the origin's answer, 1xx left out; false without one. */
    awaitable<bool> read_answer(ExchangePtr exchange, beast::flat_buffer& buffer, std::optional<ResponseParser>& answer, bool head);

    const Entry* entry_of(const HttpHead& head, const std::string& target) const;
    Access access_of(const Entry& entry, const HttpHead& head, const std::string& target, const std::string& method) const;
};

void Gateway::Impl::open() {
    const tcp::endpoint endpoint(asio::ip::make_address_v4("127.0.0.1"), static_cast<asio::ip::port_type>(options.port));
    error_code ec;
    acceptor.open(endpoint.protocol(), ec);
#ifdef _WIN32
    // SO_REUSEADDR would let a second listener take the port here.
    if (!ec) acceptor.set_option(asio::detail::socket_option::boolean<SOL_SOCKET, SO_EXCLUSIVEADDRUSE>(true), ec);
#else
    if (!ec) acceptor.set_option(asio::socket_base::reuse_address(true), ec);
#endif
    if (!ec) acceptor.bind(endpoint, ec);
    if (!ec) acceptor.listen(asio::socket_base::max_listen_connections, ec);
    if (ec) throw std::runtime_error("intrusion gateway cannot listen on 127.0.0.1:" + std::to_string(options.port) + ": " + ec.message());
    bound_port = acceptor.local_endpoint().port();
}

awaitable<void> Gateway::Impl::accept() {
    asio::steady_timer pause(io);
    while (true) {
        auto [ec, socket] = co_await acceptor.async_accept(plain());
        if (ec == asio::error::operation_aborted || ec == asio::error::bad_descriptor) co_return;
        if (ec) {
            pause.expires_after(std::chrono::seconds(1));
            (void)co_await pause.async_wait(plain());
            continue;
        }
        if (clients.size() >= kMostConnections) continue;  // closed at once
        error_code ignored;
        socket.set_option(tcp::no_delay(true), ignored);
        const auto client = std::make_shared<Client>(std::move(socket));
        clients.insert(client);
        asio::co_spawn(io, serve(client), [this, client](std::exception_ptr) {
            client->close();
            clients.erase(client);
        });
    }
}

awaitable<void> Gateway::Impl::serve(ClientPtr client) {
    for (bool first = true;; first = false) {
        if (!first && client->buffer.size() == 0) {
            const auto [quiet] = co_await client->socket.async_wait(tcp::socket::wait_read, until(Clock::now() + kKeepAlive));
            if (quiet) co_return;
        }
        const auto parser = std::make_shared<RequestParser>();
        parser->header_limit(static_cast<std::uint32_t>(kMostHeaderBytes));
        parser->body_limit(boost::none);
        const auto started = Clock::now();
        const auto [ec, size] = co_await http::async_read_header(client->socket, client->buffer, *parser, until(started + kHeaderTime));
        if (ec || !co_await handle(client, parser, started)) co_return;
    }
}

const Entry* Gateway::Impl::entry_of(const HttpHead& head, const std::string& target) const {
    // Exactly one Host, and nothing that names another authority.
    if (head.given("host") != 1 || target.empty() || target.front() != '/' || target.starts_with("//") || target.size() > kMostTargetBytes) return nullptr;
    const auto found = entries.find(lapilli::text::ascii_lower(*head.find("host")));
    return found == entries.end() ? nullptr : &found->second;
}

Access Gateway::Impl::access_of(const Entry& entry, const HttpHead& head, const std::string& target, const std::string& method) const {
    Access access;
    access.service = entry.route.service;
    access.hostname = entry.route.hostname;
    access.client_ip = head.text("cf-connecting-ip");
    access.country = head.text("cf-ipcountry");
    access.path = from_latin1(target.substr(0, target.find('?')));
    access.method = method;
    access.at = options.now_ms();
    access.request_id = options.new_id();
    access.foreign_paths = entry.route.foreign_paths;
    access.foreign_header = has_any_header(entry.route.foreign_headers, head);
    if (entry.route.foreign_sources) {
        access.source_paths = entry.route.foreign_sources->paths;
        access.source_matched = in_ranges(entry.sources, access.client_ip);
    }
    return access;
}

awaitable<bool> Gateway::Impl::handle(ClientPtr client, std::shared_ptr<RequestParser> parser, Clock::time_point started) {
    const auto& request = parser->get();
    HttpHead head = head_of(request);
    const bool upgraded = parser->upgrade() && head.find("upgrade") != nullptr;
    const std::string target(request.target());
    if (request.method() == http::verb::unknown || request.method() == http::verb::connect) co_return false;
    // Framed in a way that is not certain to be read alike on the other side.
    if (const std::string* coding = head.find("transfer-encoding"); coding != nullptr && lapilli::text::ascii_lower(*coding) != "chunked") co_return false;
    if (!upgraded && request.version() == 11 && head.given("host") == 0) {
        (void)co_await client->send(bare_answer(400, ""));
        co_return false;
    }
    if (!upgraded && head.find("expect") != nullptr && !has_token(head, "expect", "100-continue")) {
        (void)co_await client->send(bare_answer(417, ""));
        co_return false;
    }
    const Entry* entry = entry_of(head, target);
    Access access;
    bool allowed = false;
    if (entry != nullptr) {
        access = access_of(*entry, head, target, std::string(request.method_string()));
        const Visitor visitor = visitor_of(head.text("cf-ray"), head.text("user-agent"), head.text("accept-language"));
        access.cf_ray = visitor.cf_ray;
        if (options.on_access) options.on_access(access, visitor);
        allowed = options.guard->inspect(access);
    }
    if (!allowed) {
        if (!upgraded) (void)co_await client->send(bare_answer(options.guard->rejection_status()));
        co_return false;
    }
    // The name the tunnel picked the route by is not the origin's.
    head.set("host", entry->route.origin_host());
    if (upgraded) {
        if (lapilli::text::ascii_lower(head.text("upgrade")) != "websocket") co_return false;
        co_await upgrade(client, entry->origin, std::move(access), "GET " + target + " HTTP/1.1\r\n" + head.lines() + "\r\n");
        co_return false;
    }
    const auto exchange = std::make_shared<Exchange>();
    exchange->client = client;
    exchange->request = parser;
    exchange->upstream = std::make_shared<Upstream>(io, tls, entry->origin);
    exchange->request_deadline = started + kRequestTime;
    client->upstream = exchange->upstream;
    const bool keep = co_await proxy(exchange, std::move(access), std::move(head));
    exchange->answered = true;
    exchange->upstream->close();
    if (!keep) co_return false;
    client->socket.cancel();  // the watch of send_body
    co_return true;
}

awaitable<bool> Gateway::Impl::proxy(ExchangePtr exchange, Access access, HttpHead head) {
    const auto& request = exchange->request->get();
    const bool chunked = request.chunked();
    const bool may_have_body = request.method() != http::verb::get && request.method() != http::verb::head && request.method() != http::verb::delete_ &&
                               request.method() != http::verb::options && request.method() != http::verb::trace;
    if (!chunked && head.find("content-length") == nullptr && may_have_body) head.set("content-length", "0");
    if (has_token(head, "expect", "100-continue") && !co_await exchange->client->send("HTTP/1.1 100 Continue\r\n\r\n")) co_return false;
    head.set("connection", "close");
    const std::string text = std::string(request.method_string()) + " " + std::string(request.target()) + " HTTP/1.1\r\n" + head.lines() + "\r\n";

    bool reached = co_await exchange->upstream->connect(Clock::now() + kIdle);
    if (reached) {
        const auto [ec, size] = co_await asio::async_write(*exchange->upstream, asio::buffer(text), until(Clock::now() + kIdle));
        reached = !ec;
    }
    exchange->active = Clock::now();
    std::optional<ResponseParser> answer;
    beast::flat_buffer buffer;
    if (reached) {
        asio::co_spawn(io, send_body(exchange, chunked), asio::detached);
        reached = co_await read_answer(exchange, buffer, answer, request.method() == http::verb::head);
    }
    if (!reached) {
        (void)co_await exchange->client->send(bare_answer(502));
        co_return false;
    }
    options.guard->response(access, answer->get().result_int());
    co_return co_await relay_answer(exchange, *answer, buffer);
}

awaitable<void> Gateway::Impl::send_body(ExchangePtr exchange, bool chunked) {
    auto& parser = *exchange->request;
    Client& client = *exchange->client;
    std::array<char, 16384> chunk{};
    while (!parser.is_done()) {
        const auto [ec, size] = co_await read_body(client.socket, client.buffer, parser, chunk, exchange->request_deadline);
        if (exchange->answered) co_return;
        if (ec) {
            client.close();
            co_return;
        }
        if (size == 0) continue;
        const Piece piece(std::string_view(chunk.data(), size), chunked);
        const auto [broken, sent] = co_await asio::async_write(*exchange->upstream, piece.buffers, until(Clock::now() + kIdle));
        // The origin may have answered without reading it all.
        if (broken) co_return;
        exchange->active = Clock::now();
    }
    if (chunked) {
        const Piece last("", true);
        const auto [broken, sent] = co_await asio::async_write(*exchange->upstream, last.buffers, until(Clock::now() + kIdle));
        if (broken) co_return;
        exchange->active = Clock::now();
    }
    exchange->body_sent = true;
    if (exchange->answered) co_return;
    // From here on only the client's leaving can come, or its next request.
    asio::steady_timer pause(io);
    while (true) {
        const auto [stopped] = co_await client.socket.async_wait(tcp::socket::wait_read, plain());
        if (stopped || exchange->answered || !client.socket.is_open()) co_return;
        // On Windows the wait can end with nothing there, and the answer may still be on its way: only the end of the
        // connection closes it.
        error_code ec;
        std::array<char, 1> next{};
        client.socket.non_blocking(true, ec);
        if (!ec) (void)client.socket.receive(asio::buffer(next), tcp::socket::message_peek, ec);
        if (!ec) co_return;
        if (ec != asio::error::would_block && ec != asio::error::try_again) {
            client.close();
            co_return;
        }
        pause.expires_after(std::chrono::milliseconds(10));
        (void)co_await pause.async_wait(plain());
        if (exchange->answered || !client.socket.is_open()) co_return;
    }
}

awaitable<bool> Gateway::Impl::read_answer(ExchangePtr exchange, beast::flat_buffer& buffer, std::optional<ResponseParser>& answer, bool head) {
    while (true) {
        answer.emplace();
        answer->header_limit(static_cast<std::uint32_t>(kMostHeaderBytes));
        answer->body_limit(boost::none);
        if (head) answer->skip(true);
        while (true) {
            const auto [ec, size] = co_await http::async_read_header(*exchange->upstream, buffer, *answer, until(exchange->active + kIdle));
            if (!ec) break;
            // The body was still going up: the wait starts from there.
            if (ec != asio::error::operation_aborted || Clock::now() - exchange->active >= kIdle) co_return false;
        }
        exchange->active = Clock::now();
        const auto status = answer->get().result_int();
        if (status == 101) co_return false;  // nobody asked for it
        if (status >= 200) co_return true;
    }
}

awaitable<bool> Gateway::Impl::relay_answer(ExchangePtr exchange, ResponseParser& answer, beast::flat_buffer& buffer) {
    Client& client = *exchange->client;
    const auto& request = exchange->request->get();
    const int status = static_cast<int>(answer.get().result_int());
    HttpHead head = head_of(answer.get());
    const bool body = request.method() != http::verb::head && status != 204 && status != 304;
    bool chunked = body && head.find("content-length") == nullptr && request.version() >= 11;
    if (!chunked && request.method() != http::verb::head) head.erase("transfer-encoding");
    else if (chunked && !has_token(head, "transfer-encoding", "chunked")) head.set("transfer-encoding", "chunked");
    // Without a length and without chunks the body ends with the connection.
    bool keep = exchange->request->get().keep_alive() && (!body || chunked || head.find("content-length") != nullptr);
    if (has_token(head, "connection", "close")) keep = false;
    head.set("connection", keep ? "keep-alive" : "close");
    if (!keep) head.erase("keep-alive");
    else if (head.find("keep-alive") == nullptr) head.set("keep-alive", "timeout=5");
    if (!co_await client.send(status_line(status) + head.lines() + (head.find("date") == nullptr ? date_line() : "") + "\r\n")) co_return false;
    if (!body) co_return keep && exchange->body_sent;

    std::array<char, 16384> chunk{};
    while (!answer.is_done()) {
        const auto [ec, size] = co_await read_body(*exchange->upstream, buffer, answer, chunk, Clock::now() + kIdle);
        if (ec) co_return false;  // cut off: the client must see that too
        if (size == 0) continue;
        const Piece piece(std::string_view(chunk.data(), size), chunked);
        const auto [broken, sent] = co_await asio::async_write(client.socket, piece.buffers, until(Clock::now() + kIdle));
        if (broken) co_return false;
    }
    if (chunked) {
        const Piece last("", true);
        const auto [broken, sent] = co_await asio::async_write(client.socket, last.buffers, until(Clock::now() + kIdle));
        if (broken) co_return false;
    }
    co_return keep && exchange->body_sent;
}

awaitable<void> Gateway::Impl::upgrade(ClientPtr client, Origin origin, Access access, std::string request) {
    const auto upstream = std::make_shared<Upstream>(io, tls, origin);
    client->upstream = upstream;
    const auto deadline = Clock::now() + kUpgradeTime;
    if (!co_await upstream->connect(deadline)) co_return;
    const auto [not_sent, sent] = co_await asio::async_write(*upstream, asio::buffer(request), until(deadline));
    if (not_sent) co_return;
    ResponseParser answer;
    beast::flat_buffer buffer;
    const auto [ec, size] = co_await http::async_read_header(*upstream, buffer, answer, until(deadline));
    if (ec) co_return;
    options.guard->response(access, static_cast<int>(answer.get().result_int()));
    if (answer.get().result_int() != 101) co_return;
    const HttpHead given = head_of(answer.get());
    std::string agreed = "HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n";
    for (const char* name : {"sec-websocket-accept", "sec-websocket-protocol", "sec-websocket-extensions"}) {
        if (const std::string* value = given.find(name)) agreed += std::string(name) + ": " + *value + "\r\n";
    }
    agreed += "\r\n" + beast::buffers_to_string(buffer.data());
    if (!co_await client->send(std::move(agreed))) co_return;
    const auto [broken, early] = co_await asio::async_write(*upstream, client->buffer.data(), plain());
    if (!broken) co_await tunnel(client, upstream);
}

awaitable<void> Gateway::Impl::tunnel(ClientPtr client, UpstreamPtr upstream) {
    // Either side's end is the end of both.
    asio::co_spawn(io, pump(client->socket, *upstream), [client, upstream](std::exception_ptr) { client->close(); });
    co_await pump(*upstream, client->socket);
    client->close();
}

Gateway::Gateway(GatewayOptions options) : impl_(std::make_shared<Impl>(std::move(options))) {}

Gateway::~Gateway() { stop(); }

void Gateway::start() {
    impl_->open();
    asio::co_spawn(impl_->io, impl_->accept(), asio::detached);
    impl_->thread = std::thread([impl = impl_] {
        impl->io.run();
        std::lock_guard lock(impl->mutex);
        impl->finished = true;
        impl->wake.notify_all();
    });
}

void Gateway::close_connections() {
    asio::post(impl_->io, [impl = impl_.get()] {
        for (const ClientPtr& client : impl->clients) client->close();
    });
}

void Gateway::stop() {
    if (!impl_->thread.joinable()) return;
    asio::post(impl_->io, [impl = impl_.get()] {
        error_code ignored;
        impl->acceptor.close(ignored);
        for (const ClientPtr& client : impl->clients) client->close();
    });
    {
        // Everything waits on a socket that is closed now; only a name that is being looked up takes longer.
        std::unique_lock lock(impl_->mutex);
        impl_->wake.wait_for(lock, std::chrono::seconds(3), [this] { return impl_->finished; });
    }
    impl_->io.stop();
    impl_->thread.join();
}

int Gateway::port() const { return impl_->bound_port; }

} // namespace excubitor::intrusion
