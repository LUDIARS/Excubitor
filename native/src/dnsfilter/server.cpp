// Domain: dns-filter
#include "dnsfilter/server.hpp"

#include "dnsfilter/message.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/awaitable.hpp>
#include <boost/asio/cancel_at.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/ip/v6_only.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>

#include <atomic>
#include <chrono>
#include <deque>
#include <memory>
#include <optional>
#include <stdexcept>
#include <thread>
#include <utility>

namespace excubitor::dnsfilter {
namespace {

namespace asio = boost::asio;
using asio::awaitable;
using asio::ip::tcp;
using asio::ip::udp;
using boost::system::error_code;
using lapilli::Json;
using Clock = std::chrono::steady_clock;

constexpr std::size_t kMostConnections = 64;
constexpr std::chrono::seconds kIdle{10};
/** The largest UDP datagram and the largest TCP message. */
constexpr std::size_t kMostBytes = 65535;

/** The names Node gives these errors; the system's own text comes in the system's language and code page. */
std::string error_name(const error_code& ec) {
    static const std::pair<error_code, const char*> kNames[] = {
        {asio::error::connection_refused, "ECONNREFUSED"}, {asio::error::connection_reset, "ECONNRESET"},
        {asio::error::host_unreachable, "EHOSTUNREACH"},   {asio::error::network_unreachable, "ENETUNREACH"},
        {asio::error::address_in_use, "EADDRINUSE"},       {asio::error::access_denied, "EACCES"},
        {asio::error::timed_out, "ETIMEDOUT"},             {asio::error::message_size, "EMSGSIZE"},
    };
    for (const auto& [known, name] : kNames) {
        if (ec == known) return name;
    }
    // Windows and Linux have no common name for it in Asio.
    if (ec == boost::system::errc::address_not_available) return "EADDRNOTAVAIL";
    return "E" + std::to_string(ec.value());
}

[[noreturn]] void fail(const std::string& what, const error_code& ec) { throw std::runtime_error(what + " " + error_name(ec)); }

/** One client's TCP connection: answers go out whole, in the order they are ready. */
struct Connection {
    explicit Connection(tcp::socket accepted) : socket(std::move(accepted)) {}
    tcp::socket socket;
    std::string client;
    std::deque<Packet> outbox;
    void close() {
        error_code ignored;
        socket.close(ignored);
    }
};
using ConnectionPtr = std::shared_ptr<Connection>;
// Held by the coroutines that use them too (RULE_CODE_CPP C1.7).
using DatagramsPtr = std::shared_ptr<udp::socket>;
using AcceptorPtr = std::shared_ptr<tcp::acceptor>;

Packet with_length(const Packet& packet) {
    Packet out{static_cast<std::uint8_t>(packet.size() >> 8), static_cast<std::uint8_t>(packet.size() & 0xff)};
    out.insert(out.end(), packet.begin(), packet.end());
    return out;
}

} // namespace

struct Server::Impl {
    Impl(ServerSettings given, ServerDeps with)
        : settings(std::move(given)), deps(std::move(with)), clients(settings.extra_clients), upstream(asio::ip::make_address(settings.upstream.host)) {}

    ServerSettings settings;
    ServerDeps deps;
    Clients clients;
    asio::ip::address upstream;
    std::atomic<int> in_flight{0};
    std::size_t connections = 0;
    asio::io_context io{1};
    // The coroutines hold them too, and go with the io_context.
    std::vector<DatagramsPtr> datagrams;
    std::vector<AcceptorPtr> acceptors;
    std::thread thread;

    template <typename Work>
    void spawn(Work work, const char* what) {
        asio::co_spawn(io, std::move(work), [this, what](std::exception_ptr failure) {
            if (!failure) return;
            try {
                std::rethrow_exception(failure);
            } catch (const std::exception& error) {
                deps.log(40, std::string("dns-filter: ") + what + " failed", Json{{"err", error.what()}});
            } catch (...) {
                deps.log(40, std::string("dns-filter: ") + what + " failed", Json{{"err", "unknown error"}});
            }
        });
    }

    void open(const Endpoint& endpoint);
    awaitable<void> serve_datagrams(DatagramsPtr socket);
    awaitable<void> answer_datagram(DatagramsPtr socket, Packet packet, udp::endpoint from);
    awaitable<void> serve_connections(AcceptorPtr acceptor);
    awaitable<void> serve_connection(ConnectionPtr connection);
    awaitable<void> answer_message(ConnectionPtr connection, Packet packet);
    /** nullopt: no answer at all. */
    awaitable<std::optional<Packet>> handle(Packet packet, std::string client, const char* transport);
    awaitable<Packet> ask_upstream(const Packet& query, bool datagram);
    awaitable<Packet> ask_by_datagram(const Packet& query, Clock::time_point deadline);
    awaitable<Packet> ask_by_stream(const Packet& query, Clock::time_point deadline);
    [[noreturn]] void upstream_failed(const error_code& ec) const {
        if (ec == asio::error::operation_aborted) {
            throw std::runtime_error("上流 " + settings.upstream.host + " が " + std::to_string(settings.upstream_timeout_ms) + "ms 応答しない");
        }
        if (ec == asio::error::eof) throw std::runtime_error("上流が応答の前に接続を閉じた");
        fail("上流 " + settings.upstream.text(), ec);
    }
};

namespace {

/** Ends with operation_aborted at the deadline. */
auto until(Clock::time_point deadline) { return asio::cancel_at(deadline, asio::as_tuple(asio::use_awaitable)); }
auto plain() { return asio::as_tuple(asio::use_awaitable); }

} // namespace

void Server::Impl::open(const Endpoint& endpoint) {
    const auto address = asio::ip::make_address(endpoint.host);
    const auto port = static_cast<asio::ip::port_type>(endpoint.port);
    const auto check = [&endpoint](const error_code& ec) {
        if (ec) fail(endpoint.text() + " で待ち受けられない:", ec);
    };
    const auto prepare = [&](auto& socket, const auto& local) {
        error_code ec;
        socket.open(local.protocol(), ec);
        if (!ec && address.is_v6()) socket.set_option(asio::ip::v6_only(true), ec);
#ifndef _WIN32
        // Connections of the last run may still be closing.
        if (!ec) socket.set_option(asio::socket_base::reuse_address(std::is_same_v<std::decay_t<decltype(socket)>, tcp::acceptor>), ec);
#endif
        if (!ec) socket.bind(local, ec);
        check(ec);
    };
    prepare(*datagrams.emplace_back(std::make_shared<udp::socket>(io)), udp::endpoint(address, port));
    prepare(*acceptors.emplace_back(std::make_shared<tcp::acceptor>(io)), tcp::endpoint(address, port));
    error_code ec;
    acceptors.back()->listen(asio::socket_base::max_listen_connections, ec);
    check(ec);
}

awaitable<void> Server::Impl::serve_datagrams(DatagramsPtr socket) {
    Packet buffer(kMostBytes);
    asio::steady_timer pause(io);
    while (true) {
        udp::endpoint from;
        const auto [ec, size] = co_await socket->async_receive_from(asio::buffer(buffer), from, plain());
        if (ec == asio::error::operation_aborted || ec == asio::error::bad_descriptor) co_return;
        if (ec) {
            // Windows tells here that an earlier answer reached nobody.
            if (ec != asio::error::connection_reset && ec != asio::error::connection_refused) {
                deps.log(40, "dns-filter: udp socket error", Json{{"err", error_name(ec)}});
                pause.expires_after(std::chrono::seconds(1));
                (void)co_await pause.async_wait(plain());
            }
            continue;
        }
        spawn(answer_datagram(socket, Packet(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(size)), from), "udp query");
    }
}

awaitable<void> Server::Impl::answer_datagram(DatagramsPtr socket, Packet packet, udp::endpoint from) {
    const auto answer = co_await handle(std::move(packet), from.address().to_string(), "udp");
    if (answer) (void)co_await socket->async_send_to(asio::buffer(*answer), from, plain());
}

awaitable<void> Server::Impl::serve_connections(AcceptorPtr acceptor) {
    asio::steady_timer pause(io);
    while (true) {
        auto [ec, socket] = co_await acceptor->async_accept(plain());
        if (ec == asio::error::operation_aborted || ec == asio::error::bad_descriptor) co_return;
        if (ec) {
            deps.log(40, "dns-filter: tcp server error", Json{{"err", error_name(ec)}});
            pause.expires_after(std::chrono::seconds(1));
            (void)co_await pause.async_wait(plain());
            continue;
        }
        if (connections >= kMostConnections) continue;  // closed at once
        error_code gone;
        const auto from = socket.remote_endpoint(gone);
        if (gone) continue;
        auto connection = std::make_shared<Connection>(std::move(socket));
        connection->client = from.address().to_string();
        spawn(serve_connection(std::move(connection)), "tcp connection");
    }
}

awaitable<void> Server::Impl::serve_connection(ConnectionPtr connection) {
    struct Counted {
        std::size_t& count;
        explicit Counted(std::size_t& value) : count(value) { ++count; }
        ~Counted() { --count; }
    } counted(connections);
    while (true) {
        std::uint8_t length[2];
        const auto [no_length, got] = co_await asio::async_read(connection->socket, asio::buffer(length), until(Clock::now() + kIdle));
        if (no_length) break;
        Packet packet(static_cast<std::size_t>(length[0] << 8 | length[1]));
        const auto [no_message, read] = co_await asio::async_read(connection->socket, asio::buffer(packet), until(Clock::now() + kIdle));
        if (no_message) break;
        spawn(answer_message(connection, std::move(packet)), "tcp query");
    }
    connection->close();
}

awaitable<void> Server::Impl::answer_message(ConnectionPtr connection, Packet packet) {
    const auto answer = co_await handle(std::move(packet), connection->client, "tcp");
    if (!answer) {
        connection->close();
        co_return;
    }
    connection->outbox.push_back(with_length(*answer));
    if (connection->outbox.size() > 1) co_return;  // the one that is writing takes it along
    while (!connection->outbox.empty()) {
        const auto [ec, sent] = co_await asio::async_write(connection->socket, asio::buffer(connection->outbox.front()), until(Clock::now() + kIdle));
        if (ec) {
            connection->close();
            co_return;
        }
        connection->outbox.pop_front();
    }
}

awaitable<std::optional<Packet>> Server::Impl::handle(Packet packet, std::string client, const char* transport) {
    if (!clients.allow(client)) {
        deps.count(false);
        co_return std::nullopt;
    }
    const QueryRead read = read_query(packet);
    if (!read.query) {
        deps.count(true);
        if (!read.id) co_return std::nullopt;
        co_return header_with_code(*read.id, kFormatError);
    }
    const Query& query = *read.query;
    const long long started = deps.now_ms();
    QueryRecord record;
    record.at_ms = started;
    record.client = client;
    record.transport = transport;
    record.name = query.name;
    record.type = type_name(query.type);
    const auto done = [&](const char* action, int code) {
        record.action = action;
        record.code = code;
        record.elapsed_ms = deps.now_ms() - started;
        deps.record(record);
    };
    const auto refuse = [&](const char* action, int code, std::optional<std::string> detail = std::nullopt) {
        record.detail = std::move(detail);
        done(action, code);
        return answer_with_code(packet, query, code);
    };

    if (query.opcode != 0) co_return refuse("failed", kNotImplemented, "opcode " + std::to_string(query.opcode) + " は中継しない");
    const Decision decision = deps.decide(query.name);
    if (decision.blocked) {
        record.rule = decision.rule;
        record.source = decision.source;
        co_return refuse("blocked", kNameUnknown);
    }
    if (in_flight >= settings.most_in_flight) {
        co_return refuse("failed", kServerFailure, "同時に中継できる " + std::to_string(settings.most_in_flight) + " 件を超えた");
    }
    struct Counted {
        std::atomic<int>& count;
        explicit Counted(std::atomic<int>& value) : count(value) { ++count; }
        ~Counted() { --count; }
    } counted(in_flight);
    std::string failure;
    try {
        Packet response = co_await ask_upstream(packet, std::string_view(transport) == "udp");
        const UpstreamAnswer answer = read_answer(response, query);
        if (answer.refusal.empty()) {
            record.rule = decision.rule;
            record.source = decision.source;
            done("allowed", answer.code);
            if (answer.code == kNoError && !answer.addresses.empty()) deps.on_answer(query.name, answer.addresses);
            co_return response;
        }
        failure = "上流の応答が不正: " + answer.refusal;
    } catch (const std::exception& error) {
        failure = error.what();
    }
    co_return refuse("failed", kServerFailure, failure);
}

awaitable<Packet> Server::Impl::ask_upstream(const Packet& query, bool datagram) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(settings.upstream_timeout_ms);
    if (datagram) co_return co_await ask_by_datagram(query, deadline);
    co_return co_await ask_by_stream(query, deadline);
}

awaitable<Packet> Server::Impl::ask_by_datagram(const Packet& query, Clock::time_point deadline) {
    // A socket of its own for each query: another port each time, and no two queries with one id.
    const udp::endpoint to(upstream, static_cast<asio::ip::port_type>(settings.upstream.port));
    udp::socket socket(io, udp::endpoint(to.protocol(), 0));
    const auto [not_sent, sent] = co_await socket.async_send_to(asio::buffer(query), to, until(deadline));
    if (not_sent) upstream_failed(not_sent);
    Packet buffer(kMostBytes);
    while (true) {
        udp::endpoint from;
        const auto [ec, size] = co_await socket.async_receive_from(asio::buffer(buffer), from, until(deadline));
        if (ec) upstream_failed(ec);
        // Somebody else's answer, or one to another query: go on waiting.
        if (from != to || size < 2 || buffer[0] != query[0] || buffer[1] != query[1]) continue;
        buffer.resize(size);
        co_return buffer;
    }
}

awaitable<Packet> Server::Impl::ask_by_stream(const Packet& query, Clock::time_point deadline) {
    tcp::socket socket(io);
    const auto [no_connection] = co_await socket.async_connect(tcp::endpoint(upstream, static_cast<asio::ip::port_type>(settings.upstream.port)), until(deadline));
    if (no_connection) upstream_failed(no_connection);
    const Packet message = with_length(query);
    const auto [not_sent, sent] = co_await asio::async_write(socket, asio::buffer(message), until(deadline));
    if (not_sent) upstream_failed(not_sent);
    std::uint8_t length[2];
    const auto [no_length, got] = co_await asio::async_read(socket, asio::buffer(length), until(deadline));
    if (no_length) upstream_failed(no_length);
    Packet answer(static_cast<std::size_t>(length[0] << 8 | length[1]));
    const auto [no_answer, read] = co_await asio::async_read(socket, asio::buffer(answer), until(deadline));
    if (no_answer) upstream_failed(no_answer);
    co_return answer;
}

Server::Server(ServerSettings settings, ServerDeps deps) : impl_(std::make_unique<Impl>(std::move(settings), std::move(deps))) {}

Server::~Server() {
    impl_->io.stop();
    if (impl_->thread.joinable()) impl_->thread.join();
}

void Server::start() {
    for (const auto& endpoint : impl_->settings.listen) impl_->open(endpoint);
    for (const auto& socket : impl_->datagrams) impl_->spawn(impl_->serve_datagrams(socket), "udp listener");
    for (const auto& acceptor : impl_->acceptors) impl_->spawn(impl_->serve_connections(acceptor), "tcp listener");
    impl_->thread = std::thread([impl = impl_.get()] { impl->io.run(); });
}

int Server::in_flight() const { return impl_->in_flight; }

} // namespace excubitor::dnsfilter
