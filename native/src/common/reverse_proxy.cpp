// Domain: shared-primitives
#include "common/reverse_proxy.hpp"

#include <lapilli/http/tls.hpp>
#include <lapilli/text.hpp>

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancel_at.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/connect.hpp>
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
#include <exception>
#include <format>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>
#include <utility>

namespace excubitor {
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
constexpr std::chrono::seconds kKeepAlive{5};
constexpr std::chrono::seconds kUpgradeTime{15};
/** For writing what is ready. */
constexpr std::chrono::seconds kWriteTime{60};

/** Ends with operation_aborted at the deadline. */
auto until(Clock::time_point deadline) { return asio::cancel_at(deadline, asio::as_tuple(asio::use_awaitable)); }
auto plain() { return asio::as_tuple(asio::use_awaitable); }

/** The connection to an origin, plain or TLS. */
class Upstream {
public:
    using executor_type = tcp::socket::executor_type;

    Upstream(asio::io_context& io, asio::ssl::context& tls_context, const ProxyOrigin& origin) : socket_(io), origin_(origin) {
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
    ProxyOrigin origin_;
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
        const auto [ec, sent] = co_await asio::async_write(socket, asio::buffer(text), until(Clock::now() + kWriteTime));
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
    std::optional<Clock::time_point> answer_deadline;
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

std::string written(const ProxyAnswer& answer, bool keep, bool head_only) {
    std::string out = status_line(answer.status);
    for (const auto& [name, value] : answer.headers) out += name + ": " + value + "\r\n";
    out += keep ? "connection: keep-alive\r\nkeep-alive: timeout=5\r\n" : "connection: close\r\n";
    out += "content-length: " + std::to_string(answer.body.size()) + "\r\n" + date_line() + "\r\n";
    return head_only ? out : out + answer.body;
}

/** Of a request that is not asked about. */
std::string refusal(int status) { return written({.status = status, .headers = {}, .body = {}, .close = true}, false, false); }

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

/** Passes on what comes from one side until it ends. */
template <typename From, typename To>
awaitable<void> pump(std::shared_ptr<From> from, std::shared_ptr<To> to) {
    std::array<char, 16384> chunk{};
    while (true) {
        const auto [ended, size] = co_await from->async_read_some(asio::buffer(chunk), plain());
        if (ended) co_return;
        const auto [broken, sent] = co_await asio::async_write(*to, asio::buffer(chunk.data(), size), plain());
        if (broken) co_return;
    }
}

} // namespace

struct ReverseProxy::Impl : std::enable_shared_from_this<ReverseProxy::Impl> {
    explicit Impl(ReverseProxyOptions given) : options(std::move(given)) {
        lapilli::http::configure_client_tls(tls.native_handle());
    }

    ReverseProxyOptions options;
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
    /** Runs `work` on its own (RULE_CODE_CPP C1.7): what it throws is told, and `after` follows either way. `work` holds what it uses;
     *  this object outlives it, because stop() ends the io_context and joins its thread. */
    void run_apart(awaitable<void> work, const char* what, std::function<void()> after);
    void report(const char* what, const std::exception_ptr& failure) const noexcept;
    void keep_accepting();
    awaitable<void> accept();
    awaitable<void> serve(ClientPtr client);
    /** False when the connection must end. */
    awaitable<bool> handle(ClientPtr client, std::shared_ptr<RequestParser> parser, Clock::time_point started);
    awaitable<bool> proxy(ExchangePtr exchange, ProxyForward& forward);
    awaitable<void> send_body(ExchangePtr exchange, bool chunked);
    awaitable<bool> relay_answer(ExchangePtr exchange, ResponseParser& answer, beast::flat_buffer& buffer, ProxyForward& forward);
    /** The body whole and changed; false when the connection must end. */
    awaitable<bool> send_changed(ExchangePtr exchange, ResponseParser& answer, beast::flat_buffer& buffer, HttpHead head, ProxyTransform transform, const ProxyAnswer& unreachable);
    awaitable<void> upgrade(ClientPtr client, ProxyForward& forward);
    awaitable<void> tunnel(ClientPtr client, UpstreamPtr upstream);
    /** The next head of the origin's answer, 1xx left out; false without one. */
    awaitable<bool> read_answer(ExchangePtr exchange, beast::flat_buffer& buffer, std::optional<ResponseParser>& answer, bool head);
};

void ReverseProxy::Impl::open() {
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
    if (ec) throw std::runtime_error(options.name + " cannot listen on 127.0.0.1:" + std::to_string(options.port) + ": " + ec.message());
    bound_port = acceptor.local_endpoint().port();
}

void ReverseProxy::Impl::report(const char* what, const std::exception_ptr& failure) const noexcept {
    if (!options.on_failure) return;
    try {
        std::string message = options.name + ": " + what + " failed: ";
        try {
            std::rethrow_exception(failure);
        } catch (const std::exception& error) {
            message += error.what();
        } catch (...) {
            message += "unknown error";
        }
        options.on_failure(message);
    } catch (...) {
        // Telling it failed as well: nobody is left to tell.
        return;
    }
}

void ReverseProxy::Impl::run_apart(awaitable<void> work, const char* what, std::function<void()> after) {
    asio::co_spawn(io, std::move(work), [this, what, after = std::move(after)](const std::exception_ptr& failure) {
        if (failure) report(what, failure);
        if (after) after();
    });
}

void ReverseProxy::Impl::keep_accepting() {
    // It ends by itself only when the acceptor is closed.
    run_apart(accept(), "accepting a connection", [this] {
        if (acceptor.is_open()) keep_accepting();
    });
}

awaitable<void> ReverseProxy::Impl::accept() {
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
        run_apart(serve(client), "serving a connection", [this, client] {
            client->close();
            clients.erase(client);
        });
    }
}

awaitable<void> ReverseProxy::Impl::serve(ClientPtr client) {
    for (bool first = true;; first = false) {
        if (!first && client->buffer.size() == 0) {
            const auto [quiet] = co_await client->socket.async_wait(tcp::socket::wait_read, until(Clock::now() + kKeepAlive));
            if (quiet) co_return;
        }
        const auto parser = std::make_shared<RequestParser>();
        parser->header_limit(static_cast<std::uint32_t>(kMostHeaderBytes));
        parser->body_limit(boost::none);
        const auto started = Clock::now();
        const auto [ec, size] = co_await http::async_read_header(client->socket, client->buffer, *parser, until(started + options.header_time));
        if (ec || !co_await handle(client, parser, started)) co_return;
    }
}

awaitable<bool> ReverseProxy::Impl::handle(ClientPtr client, std::shared_ptr<RequestParser> parser, Clock::time_point started) {
    const auto& request = parser->get();
    ProxyRequest asked{.method = std::string(request.method_string()), .target = std::string(request.target()), .head = head_of(request), .upgrade = false};
    asked.upgrade = parser->upgrade() && asked.head.find("upgrade") != nullptr;
    const bool upgraded = asked.upgrade;
    if (request.method() == http::verb::unknown || request.method() == http::verb::connect) co_return false;
    // Framed in a way that is not certain to be read alike on the other side.
    if (const std::string* coding = asked.head.find("transfer-encoding"); coding != nullptr && lapilli::text::ascii_lower(*coding) != "chunked") co_return false;
    if (!upgraded && request.version() == 11 && asked.head.given("host") == 0) {
        (void)co_await client->send(refusal(400));
        co_return false;
    }
    if (!upgraded && asked.head.find("expect") != nullptr && !has_token(asked.head, "expect", "100-continue")) {
        (void)co_await client->send(refusal(417));
        co_return false;
    }
    ProxyDecision decision = options.decide(std::move(asked));
    if (std::holds_alternative<ProxyDrop>(decision)) co_return false;
    if (const auto* answer = std::get_if<ProxyAnswer>(&decision)) {
        const bool keep = !upgraded && !answer->close && parser->is_done() && request.keep_alive();
        co_return co_await client->send(written(*answer, keep, request.method() == http::verb::head)) && keep;
    }
    auto& forward = std::get<ProxyForward>(decision);
    if (upgraded) {
        co_await upgrade(client, forward);
        co_return false;
    }
    const auto exchange = std::make_shared<Exchange>();
    exchange->client = client;
    exchange->request = parser;
    exchange->upstream = std::make_shared<Upstream>(io, tls, forward.origin);
    exchange->request_deadline = started + options.request_time;
    if (options.answer_time) exchange->answer_deadline = started + *options.answer_time;
    client->upstream = exchange->upstream;
    const bool keep = co_await proxy(exchange, forward);
    exchange->answered = true;
    exchange->upstream->close();
    if (!keep) co_return false;
    client->socket.cancel();  // the watch of send_body
    co_return true;
}

awaitable<bool> ReverseProxy::Impl::proxy(ExchangePtr exchange, ProxyForward& forward) {
    HttpHead& head = forward.head;
    const auto& request = exchange->request->get();
    const bool chunked = request.chunked();
    const bool may_have_body = request.method() != http::verb::get && request.method() != http::verb::head && request.method() != http::verb::delete_ &&
                               request.method() != http::verb::options && request.method() != http::verb::trace;
    // The frame the body has here, whatever became of its headers.
    if (chunked) {
        head.erase("content-length");
        if (head.find("transfer-encoding") == nullptr) head.set("transfer-encoding", "chunked");
    } else if (head.find("content-length") == nullptr) {
        const auto length = exchange->request->content_length();
        if (length || may_have_body) head.set("content-length", std::to_string(length.value_or(0)));
    }
    if (has_token(head, "expect", "100-continue") && !co_await exchange->client->send("HTTP/1.1 100 Continue\r\n\r\n")) co_return false;
    head.set("connection", "close");
    const std::string text = std::string(request.method_string()) + " " + forward.target + " HTTP/1.1\r\n" + head.lines() + "\r\n";

    bool reached = co_await exchange->upstream->connect(exchange->answer_deadline.value_or(Clock::now() + options.idle));
    if (reached) {
        const auto [ec, size] = co_await asio::async_write(*exchange->upstream, asio::buffer(text), until(Clock::now() + kWriteTime));
        reached = !ec;
    }
    exchange->active = Clock::now();
    std::optional<ResponseParser> answer;
    beast::flat_buffer buffer;
    if (reached) {
        asio::co_spawn(io, send_body(exchange, chunked), [this, client = exchange->client](const std::exception_ptr& failure) {
            if (!failure) return;
            report("passing on a body", failure);
            client->close();
        });
        reached = co_await read_answer(exchange, buffer, answer, request.method() == http::verb::head);
    }
    if (!reached) {
        (void)co_await exchange->client->send(written(forward.unreachable, false, request.method() == http::verb::head));
        co_return false;
    }
    co_return co_await relay_answer(exchange, *answer, buffer, forward);
}

awaitable<void> ReverseProxy::Impl::send_body(ExchangePtr exchange, bool chunked) {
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
        const auto [broken, sent] = co_await asio::async_write(*exchange->upstream, piece.buffers, until(Clock::now() + kWriteTime));
        // The origin may have answered without reading it all.
        if (broken) co_return;
        exchange->active = Clock::now();
    }
    if (chunked) {
        const Piece last("", true);
        const auto [broken, sent] = co_await asio::async_write(*exchange->upstream, last.buffers, until(Clock::now() + kWriteTime));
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

awaitable<bool> ReverseProxy::Impl::read_answer(ExchangePtr exchange, beast::flat_buffer& buffer, std::optional<ResponseParser>& answer, bool head) {
    while (true) {
        answer.emplace();
        answer->header_limit(static_cast<std::uint32_t>(kMostHeaderBytes));
        answer->body_limit(boost::none);
        if (head) answer->skip(true);
        while (true) {
            const auto [ec, size] = co_await http::async_read_header(*exchange->upstream, buffer, *answer, until(exchange->answer_deadline.value_or(exchange->active + options.idle)));
            if (!ec) break;
            // The body was still going up: the wait starts from there.
            if (ec != asio::error::operation_aborted || exchange->answer_deadline || Clock::now() - exchange->active >= options.idle) co_return false;
        }
        exchange->active = Clock::now();
        const auto status = answer->get().result_int();
        if (status == 101) co_return false;  // nobody asked for it
        if (status >= 200) co_return true;
    }
}

awaitable<bool> ReverseProxy::Impl::relay_answer(ExchangePtr exchange, ResponseParser& answer, beast::flat_buffer& buffer, ProxyForward& forward) {
    Client& client = *exchange->client;
    const auto& request = exchange->request->get();
    const int status = static_cast<int>(answer.get().result_int());
    HttpHead head = head_of(answer.get());
    std::optional<ProxyTransform> transform = forward.on_answer ? forward.on_answer(status, head) : std::nullopt;
    const bool body = request.method() != http::verb::head && status != 204 && status != 304;
    if (body && transform) co_return co_await send_changed(exchange, answer, buffer, std::move(head), std::move(*transform), forward.unreachable);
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
        const auto [ec, size] = co_await read_body(*exchange->upstream, buffer, answer, chunk, Clock::now() + options.idle);
        if (ec) co_return false;  // cut off: the client must see that too
        if (size == 0) continue;
        const Piece piece(std::string_view(chunk.data(), size), chunked);
        const auto [broken, sent] = co_await asio::async_write(client.socket, piece.buffers, until(Clock::now() + kWriteTime));
        if (broken) co_return false;
    }
    if (chunked) {
        const Piece last("", true);
        const auto [broken, sent] = co_await asio::async_write(client.socket, last.buffers, until(Clock::now() + kWriteTime));
        if (broken) co_return false;
    }
    co_return keep && exchange->body_sent;
}

awaitable<bool> ReverseProxy::Impl::send_changed(ExchangePtr exchange, ResponseParser& answer, beast::flat_buffer& buffer, HttpHead head, ProxyTransform transform,
                                                   const ProxyAnswer& unreachable) {
    Client& client = *exchange->client;
    std::string whole;
    std::array<char, 16384> chunk{};
    while (!answer.is_done()) {
        const auto [ec, size] = co_await read_body(*exchange->upstream, buffer, answer, chunk, exchange->answer_deadline.value_or(Clock::now() + options.idle));
        if (ec || whole.size() + size > transform.limit) {
            (void)co_await client.send(written(ec ? unreachable : transform.too_long, false, false));
            co_return false;
        }
        whole.append(chunk.data(), size);
    }
    whole = transform.apply(std::move(whole), head);
    const bool keep = exchange->request->get().keep_alive() && !has_token(head, "connection", "close");
    head.erase("transfer-encoding");
    head.set("content-length", std::to_string(whole.size()));
    head.set("connection", keep ? "keep-alive" : "close");
    if (keep) head.set("keep-alive", "timeout=5");
    else head.erase("keep-alive");
    const std::string first = status_line(static_cast<int>(answer.get().result_int())) + head.lines() + (head.find("date") == nullptr ? date_line() : "") + "\r\n";
    if (!co_await client.send(first + whole)) co_return false;
    co_return keep && exchange->body_sent;
}

awaitable<void> ReverseProxy::Impl::upgrade(ClientPtr client, ProxyForward& forward) {
    const auto upstream = std::make_shared<Upstream>(io, tls, forward.origin);
    client->upstream = upstream;
    const auto deadline = Clock::now() + kUpgradeTime;
    const std::string request = "GET " + forward.target + " HTTP/1.1\r\n" + forward.head.lines() + "\r\n";
    if (!co_await upstream->connect(deadline)) co_return;
    const auto [not_sent, sent] = co_await asio::async_write(*upstream, asio::buffer(request), until(deadline));
    if (not_sent) co_return;
    ResponseParser answer;
    beast::flat_buffer buffer;
    const auto [ec, size] = co_await http::async_read_header(*upstream, buffer, answer, until(deadline));
    if (ec) co_return;
    HttpHead given = head_of(answer.get());
    if (forward.on_answer) (void)forward.on_answer(static_cast<int>(answer.get().result_int()), given);
    if (answer.get().result_int() != 101) co_return;
    std::string agreed = "HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n";
    for (const char* name : {"sec-websocket-accept", "sec-websocket-protocol", "sec-websocket-extensions"}) {
        if (const std::string* value = given.find(name)) agreed += std::string(name) + ": " + *value + "\r\n";
    }
    agreed += "\r\n" + beast::buffers_to_string(buffer.data());
    if (!co_await client->send(std::move(agreed))) co_return;
    const auto [broken, early] = co_await asio::async_write(*upstream, client->buffer.data(), plain());
    if (!broken) co_await tunnel(client, upstream);
}

awaitable<void> ReverseProxy::Impl::tunnel(ClientPtr client, UpstreamPtr upstream) {
    // Either side's end is the end of both.
    const std::shared_ptr<tcp::socket> socket(client, &client->socket);
    run_apart(pump(socket, upstream), "passing on a WebSocket", [client] { client->close(); });
    co_await pump(upstream, socket);
    client->close();
}

ReverseProxy::ReverseProxy(ReverseProxyOptions options) : impl_(std::make_shared<Impl>(std::move(options))) {}

ReverseProxy::~ReverseProxy() { stop(); }

void ReverseProxy::start() {
    impl_->open();
    impl_->keep_accepting();
    impl_->thread = std::thread([impl = impl_] {
        impl->io.run();
        std::lock_guard lock(impl->mutex);
        impl->finished = true;
        impl->wake.notify_all();
    });
}

void ReverseProxy::close_connections() {
    asio::post(impl_->io, [impl = impl_.get()] {
        for (const ClientPtr& client : impl->clients) client->close();
    });
}

void ReverseProxy::stop() {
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

int ReverseProxy::port() const { return impl_->bound_port; }

ProxyAnswer bare_answer(int status) { return {.status = status, .headers = {{"cache-control", "no-store"}}, .body = {}, .close = true}; }

} // namespace excubitor
