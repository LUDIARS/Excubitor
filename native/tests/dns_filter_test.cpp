// Domain: dns-filter
// Stage 5h: the DNS filter (src/dnsfilter/*.test.ts), and its sockets against an upstream of the test.
#include "dnsfilter/dns_filter.hpp"
#include "dnsfilter/message.hpp"
#include "support/test_support.hpp"

#include <lapilli/test/check.hpp>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>

#include <atomic>
#include <chrono>
#include <thread>

using namespace excubitor;
using namespace excubitor::dnsfilter;
using lapilli::Json;
namespace asio = boost::asio;
using asio::ip::tcp;
using asio::ip::udp;

namespace {

void put(Packet& out, int value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value & 0xff));
}

Packet message(int id, int flags, int answers, const std::string& name, int type) {
    Packet out;
    for (const int value : {id, flags, 1, answers, 0, 0}) put(out, value);
    std::string label;
    const auto finish = [&] {
        if (label.empty()) return;
        out.push_back(static_cast<std::uint8_t>(label.size()));
        out.insert(out.end(), label.begin(), label.end());
        label.clear();
    };
    for (const char c : name) {
        if (c == '.') finish();
        else label += c;
    }
    finish();
    out.push_back(0);
    put(out, type);
    put(out, 1);
    return out;
}

Packet query(const std::string& name, int type = 1, int id = 0x1234, int opcode = 0) { return message(id, 0x0100 | opcode << 11, 0, name, type); }

/** One answer whose name points at the question. */
void add_answer(Packet& out, int type, const Packet& data) {
    for (const int value : {0xc00c, type, 1, 0, 300, static_cast<int>(data.size())}) put(out, value);
    out.insert(out.end(), data.begin(), data.end());
}

Packet answer_to(const Packet& request, const std::string& name) {
    Packet out = message(request[0] << 8 | request[1], 0x8180, 1, name, 1);
    add_answer(out, 1, {203, 0, 113, 5});
    return out;
}

int code_of(const Packet& packet) { return packet.at(3) & 0x0f; }

/** One port of 127.0.0.1 for UDP and TCP. The number given for UDP can be taken or reserved for TCP (Windows reserves
 *  whole ranges of them, and hands out numbers in order), so it asks again often enough to leave such a range. */
struct SharedPort {
    udp::socket datagrams;
    tcp::acceptor acceptor;

    explicit SharedPort(asio::io_context& io) : datagrams(io), acceptor(io) {
        const auto here = asio::ip::make_address("127.0.0.1");
        boost::system::error_code ec;
        for (int attempt = 0; attempt < 2000; ++attempt) {
            datagrams = udp::socket(io, udp::endpoint(here, 0));
            acceptor = tcp::acceptor(io, tcp::v4());
            acceptor.bind(tcp::endpoint(here, number()), ec);
            if (!ec) acceptor.listen(asio::socket_base::max_listen_connections, ec);
            if (!ec) return;
        }
        throw boost::system::system_error(ec, "no port is free for UDP and TCP");
    }
    [[nodiscard]] unsigned short number() const { return datagrams.local_endpoint().port(); }
};

/** Answers every UDP and TCP query with 203.0.113.5; "slow.example" is never answered, "wrong.example" with another name. */
struct Upstream {
    asio::io_context io;
    SharedPort port{io};
    udp::socket& datagrams = port.datagrams;
    tcp::acceptor& acceptor = port.acceptor;
    std::atomic<bool> done{false};
    std::thread by_datagram{[this] { serve_datagrams(); }};
    std::thread by_stream{[this] { serve_streams(); }};

    ~Upstream() {
        done = true;
        boost::system::error_code ec;
        udp::socket wake(io, udp::v4());
        wake.send_to(asio::buffer("x", 1), datagrams.local_endpoint(), 0, ec);
        tcp::socket(io).connect(acceptor.local_endpoint(), ec);
        by_datagram.join();
        by_stream.join();
    }
    static std::string name_of(const Packet& packet) {
        const auto read = read_query(packet);
        return read.query ? read.query->name : "";
    }
    void serve_datagrams() {
        while (!done) {
            Packet packet(65535);
            udp::endpoint from;
            boost::system::error_code ec;
            packet.resize(datagrams.receive_from(asio::buffer(packet), from, 0, ec));
            const std::string name = name_of(packet);
            if (ec || name.empty() || name == "slow.example") continue;
            datagrams.send_to(asio::buffer(answer_to(packet, name == "wrong.example" ? "other.example" : name)), from, 0, ec);
        }
    }
    void serve_streams() {
        while (!done) {
            tcp::socket socket(io);
            boost::system::error_code ec;
            acceptor.accept(socket, ec);
            std::uint8_t length[2];
            asio::read(socket, asio::buffer(length), ec);
            if (ec) continue;
            Packet packet(static_cast<std::size_t>(length[0] << 8 | length[1]));
            asio::read(socket, asio::buffer(packet), ec);
            const Packet answer = answer_to(packet, name_of(packet));
            Packet framed{static_cast<std::uint8_t>(answer.size() >> 8), static_cast<std::uint8_t>(answer.size() & 0xff)};
            framed.insert(framed.end(), answer.begin(), answer.end());
            asio::write(socket, asio::buffer(framed), ec);
        }
    }
    [[nodiscard]] std::string address() const { return "127.0.0.1:" + std::to_string(datagrams.local_endpoint().port()); }
};

/** A port that was free a moment ago for UDP and TCP. */
int free_port() {
    asio::io_context io;
    return SharedPort(io).number();
}

struct Client {
    int port;
    asio::io_context io;

    Packet ask(const Packet& packet) {
        udp::socket socket(io, udp::endpoint(udp::v4(), 0));
        socket.send_to(asio::buffer(packet), udp::endpoint(asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(port)));
        Packet answer(65535);
        answer.resize(socket.receive(asio::buffer(answer)));
        return answer;
    }
    /** The queries one after the other over one connection; the answers as they come. */
    std::vector<Packet> ask_stream(const std::vector<Packet>& packets) {
        tcp::socket socket(io);
        socket.connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(port)));
        for (const auto& packet : packets) {
            Packet framed;
            put(framed, static_cast<int>(packet.size()));
            framed.insert(framed.end(), packet.begin(), packet.end());
            asio::write(socket, asio::buffer(framed));
        }
        std::vector<Packet> out;
        for (std::size_t i = 0; i < packets.size(); ++i) {
            std::uint8_t length[2];
            asio::read(socket, asio::buffer(length));
            Packet answer(static_cast<std::size_t>(length[0] << 8 | length[1]));
            asio::read(socket, asio::buffer(answer));
            out.push_back(std::move(answer));
        }
        return out;
    }
};

Json catalog() {
    return lapilli::json::parse(R"({"dns_filter":{"enabled":true,"rules_file":"rules.json","max_rules":2,"max_ttl_min":60,"block_doh":true,
        "blocked_domains":["Ads.example"],"allowed_domains":["*.good.example."],"allowed_clients":[],"upstream_timeout_ms":300,"max_in_flight":5,"query_log_size":10}})");
}

struct Fixture {
    test::TempDir dir;
    test::FakeEnv env;
    long long now = 1767225600000;
    int id = 0;
    Json document = catalog();
    std::mutex mutex;
    std::vector<std::string> answers;
    std::unique_ptr<DnsFilter> filter;

    Fixture() {
        DnsFilterOptions options;
        options.catalog = [this] { return document; };
        options.env = &env;
        options.root = dir.str();
        options.entries = {[this] { return "00000000-0000-4000-8000-00000000000" + std::to_string(++id); }, [this] { return now; }};
        options.on_answer = [this](const std::string& name, const std::vector<std::string>& addresses) {
            std::lock_guard lock(mutex);
            answers.push_back(name + " " + addresses.at(0));
        };
        options.log = [](int, const std::string&, const Json&) {};
        filter = std::make_unique<DnsFilter>(std::move(options));
    }
};

std::string error_of(const std::function<void()>& work) {
    try {
        work();
        return "ok";
    } catch (const std::exception& error) {
        return error.what();
    }
}

} // namespace

LAPILLI_TEST("queries: read, and answered with only a code") {
    const Packet asked = query("A.Example", 28, 7);
    const auto read = read_query(asked);
    LAPILLI_CHECK_EQ(read.query->name, "a.example");
    LAPILLI_CHECK_EQ(type_name(read.query->type), "AAAA");
    LAPILLI_CHECK_EQ(type_name(99), "TYPE99");
    const Packet refused = answer_with_code(asked, *read.query, kNameUnknown);
    LAPILLI_CHECK_EQ(refused.size(), asked.size());
    LAPILLI_CHECK_EQ(refused[2], 0x81);
    LAPILLI_CHECK_EQ(refused[3], 0x83);

    LAPILLI_CHECK(!read_query({1, 2, 3}).id);
    LAPILLI_CHECK(!read_query(message(7, 0x8180, 0, "a", 1)).id);
    Packet two = asked;
    two[5] = 2;
    LAPILLI_CHECK_EQ(read_query(two).id.value(), 7);
    LAPILLI_CHECK(!read_query(two).query);
    Packet pointer = asked;
    pointer[12] = 0xc0;
    LAPILLI_CHECK(!read_query(pointer).query);
    LAPILLI_CHECK_EQ(header_with_code(7, kFormatError)[3], 0x81);
}

LAPILLI_TEST("answers: every address, and only to the query") {
    const auto asked = *read_query(query("a.example")).query;
    Packet good = message(0x1234, 0x8180, 3, "A.example", 1);
    add_answer(good, 5, {1, 'b', 0});
    add_answer(good, 1, {203, 0, 113, 5});
    add_answer(good, 28, {0x20, 1, 0xd, 0xb8, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 5});
    LAPILLI_CHECK(read_answer(good, asked).addresses == std::vector<std::string>({"203.0.113.5", "2001:db8::5"}));
    good.pop_back();
    LAPILLI_CHECK_EQ(read_answer(good, asked).refusal, "回答が途中で切れている");
    LAPILLI_CHECK_EQ(read_answer(message(1, 0x8180, 0, "a.example", 1), asked).refusal, "ID が違う");
    LAPILLI_CHECK_EQ(read_answer(message(0x1234, 0x0100, 0, "a.example", 1), asked).refusal, "応答ではない (QR=0)");
    LAPILLI_CHECK_EQ(read_answer(message(0x1234, 0x8180, 0, "b.example", 1), asked).refusal, "質問が問い合わせと違う");
    // A name that points at itself.
    Packet circle = message(0x1234, 0x8180, 1, "a.example", 1);
    const int here = static_cast<int>(circle.size());
    put(circle, 0xc000 | here);
    LAPILLI_CHECK_EQ(read_answer(circle, asked).refusal, "回答を読めない");
}

LAPILLI_TEST("rules cover what is below them, and allowed wins") {
    LAPILLI_CHECK_EQ(read_domain(" *.Ads.Example. ").domain, "ads.example");
    for (const char* text : {"", ".", "a..b", "-a.example", "a-.example", "日本.example", "a b"}) LAPILLI_CHECK(!read_domain(text).refusal.empty());
    LAPILLI_CHECK(!read_domain(std::string(64, 'a') + ".example").refusal.empty());
    LAPILLI_CHECK_EQ(read_domain(std::string(254, 'a')).refusal, "ドメインは 253 文字まで");
    const RuleBook book{DomainSet({"ok.ads.example"}), DomainSet({"ads.example"}), DomainSet({"tracker.example", "ads.example"}), DomainSet(known_doh_domains())};
    LAPILLI_CHECK_EQ(decide("x.ads.example", book).source.value(), "api");
    LAPILLI_CHECK_EQ(decide("tracker.example", book).rule.value(), "tracker.example");
    LAPILLI_CHECK_EQ(decide("dns.google", book).source.value(), "doh");
    LAPILLI_CHECK(!decide("a.ok.ads.example", book).blocked);
    LAPILLI_CHECK(!decide("notads.example", book).source);
}

LAPILLI_TEST("settings: where to listen, whom to ask, whom to answer") {
    LAPILLI_CHECK_EQ(read_endpoint("127.0.0.1").text(), "127.0.0.1:53");
    LAPILLI_CHECK_EQ(read_endpoint("[::1]:5353").text(), "[::1]:5353");
    LAPILLI_CHECK_EQ(read_endpoint("2001:DB8::1").text(), "[2001:db8::1]:53");
    for (const char* text : {"dns.google", "1.1.1.1:0", "1.1.1.1:70000", "1.1.1.1:x", "[fe80::1%1]:53", "[1.1.1.1", ""}) {
        LAPILLI_CHECK(error_of([text] { (void)read_endpoint(text); }) != "ok");
    }
    const Clients clients({"203.0.113.0/24"});
    for (const char* address : {"127.0.0.1", "192.168.1.5", "100.100.0.1", "::1", "::ffff:10.0.0.1", "203.0.113.9"}) LAPILLI_CHECK(clients.allow(address));
    for (const char* address : {"8.8.8.8", "2001:db8::1", "::ffff:8.8.8.8", ""}) LAPILLI_CHECK(!clients.allow(address));

    test::FakeEnv env;
    LAPILLI_CHECK(resolve_settings(catalog(), env, "/w").disabled_reason.find("EXCUBITOR_DNS_FILTER_LISTEN が未設定") != std::string::npos);
    env.set("EXCUBITOR_DNS_FILTER_LISTEN", "127.0.0.1, [::1]:53");
    LAPILLI_CHECK(resolve_settings(catalog(), env, "/w").disabled_reason.find("EXCUBITOR_DNS_FILTER_UPSTREAM が未設定") != std::string::npos);
    env.set("EXCUBITOR_DNS_FILTER_UPSTREAM", "1.1.1.1");
    LAPILLI_CHECK_EQ(resolve_settings(catalog(), env, "/w").server->listen.size(), 2u);
    const auto why = [&env] { return error_of([&env] { (void)resolve_settings(catalog(), env, "/w"); }); };
    env.set("EXCUBITOR_DNS_FILTER_LISTEN", "0.0.0.0");
    LAPILLI_CHECK(why().find("0.0.0.0:53 は使えない") != std::string::npos);
    env.set("EXCUBITOR_DNS_FILTER_LISTEN", "127.0.0.1,127.0.0.1:53");
    LAPILLI_CHECK(why().find("重複している") != std::string::npos);
    env.set("EXCUBITOR_DNS_FILTER_LISTEN", "1.1.1.1");
    LAPILLI_CHECK(why().find("を上流にはできない") != std::string::npos);
}

LAPILLI_TEST("the filter answers, relays, refuses and tells what it did") {
    Upstream upstream;
    Fixture at;
    const int port = free_port();
    at.env.set("EXCUBITOR_DNS_FILTER_LISTEN", "127.0.0.1:" + std::to_string(port));
    at.env.set("EXCUBITOR_DNS_FILTER_UPSTREAM", upstream.address());
    at.filter->reconcile();
    LAPILLI_CHECK_EQ(at.filter->status().state, "running");
    Client client{port, {}};
    LAPILLI_CHECK_EQ(code_of(client.ask(query("www.ads.example"))), kNameUnknown);
    LAPILLI_CHECK_EQ(code_of(client.ask(query("dns.google"))), kNameUnknown);
    const Packet good = client.ask(query("a.good.example", 1, 99));
    LAPILLI_CHECK_EQ(code_of(good), 0);
    LAPILLI_CHECK_EQ(good[1], 99);
    LAPILLI_CHECK_EQ(code_of(client.ask(query("slow.example"))), kServerFailure);
    LAPILLI_CHECK_EQ(code_of(client.ask(query("wrong.example"))), kServerFailure);
    LAPILLI_CHECK_EQ(code_of(client.ask(query("a.example", 1, 1, 4))), kNotImplemented);
    Packet malformed = query("a.example");
    malformed[5] = 3;
    LAPILLI_CHECK_EQ(client.ask(malformed).size(), 12u);
    const auto streamed = client.ask_stream({query("b.example", 1, 5), query("x.ads.example", 1, 6)});
    LAPILLI_CHECK_EQ(streamed[0][1] + streamed[1][1], 11);

    const auto status = at.filter->status();
    LAPILLI_CHECK_EQ(status.counters.total, 9);
    LAPILLI_CHECK_EQ(status.counters.allowed, 2);
    LAPILLI_CHECK_EQ(status.counters.blocked, 3);
    LAPILLI_CHECK_EQ(status.counters.failed, 3);
    LAPILLI_CHECK_EQ(status.counters.malformed, 1);
    LAPILLI_CHECK_EQ(status.in_flight, 0);
    const auto failed = at.filter->queries(10, [](const QueryRecord& record) { return record.action == "failed"; });
    LAPILLI_CHECK_EQ(failed.at(0).detail.value(), "opcode 4 は中継しない");
    LAPILLI_CHECK_EQ(failed.at(1).detail.value(), "上流の応答が不正: 質問が問い合わせと違う");
    LAPILLI_CHECK_EQ(failed.at(2).detail.value(), "上流 127.0.0.1 が 300ms 応答しない");
    const auto allowed = at.filter->queries(10, [](const QueryRecord& record) { return record.name == "a.good.example"; });
    LAPILLI_CHECK_EQ(allowed.at(0).source.value(), "allowlist");
    {
        std::lock_guard lock(at.mutex);
        LAPILLI_CHECK_EQ(at.answers.at(0), "a.good.example 203.0.113.5");
    }

    // A setting that turns bad changes nothing while it listens.
    at.document["dns_filter"]["allowed_domains"].push_back("a b");
    at.filter->reconcile();
    LAPILLI_CHECK_EQ(at.filter->status().state, "running");
    LAPILLI_CHECK(at.filter->status().config_error->find("設定が不正: dns_filter.allowed_domains: a b") != std::string::npos);
    LAPILLI_CHECK_EQ(code_of(client.ask(query("www.ads.example"))), kNameUnknown);
    at.document = catalog();

    // A rule counts at once, and until its end.
    LAPILLI_CHECK_EQ(code_of(client.ask(query("new.example"))), 0);
    at.filter->reconcile();
    LAPILLI_CHECK(!at.filter->status().config_error);
    LAPILLI_CHECK(at.filter->add_rule("New.example", "r", 10, "me").entry.has_value());
    LAPILLI_CHECK_EQ(code_of(client.ask(query("new.example"))), kNameUnknown);
    at.now += 11 * 60000;
    at.filter->reconcile();
    LAPILLI_CHECK_EQ(code_of(client.ask(query("new.example"))), 0);
    at.filter->stop();
    LAPILLI_CHECK_EQ(at.filter->status().state, "off");
}

LAPILLI_TEST("a port that is taken is tried again later") {
    Upstream upstream;
    Fixture at;
    at.env.set("EXCUBITOR_DNS_FILTER_UPSTREAM", "192.0.2.1");
    at.env.set("EXCUBITOR_DNS_FILTER_LISTEN", upstream.address());
    at.filter->reconcile();
    LAPILLI_CHECK_EQ(at.filter->status().state, "failed");
    LAPILLI_CHECK(at.filter->status().reason->find(upstream.address() + " で待ち受けられない") != std::string::npos);
    at.env.set("EXCUBITOR_DNS_FILTER_LISTEN", "127.0.0.1:" + std::to_string(free_port()));
    at.filter->reconcile();
    LAPILLI_CHECK_EQ(at.filter->status().state, "running");
    LAPILLI_CHECK(!at.filter->status().reason);
}

LAPILLI_TEST("rules people add: checked, kept in a file, removed") {
    Fixture at;
    LAPILLI_CHECK_EQ(at.filter->rules().state, "disabled");
    LAPILLI_CHECK_EQ(at.filter->add_rule("a.example", "r", std::nullopt, "me").error, "読み込み中");
    at.filter->reconcile();
    LAPILLI_CHECK_EQ(at.filter->rules().state, "ok");
    LAPILLI_CHECK_EQ(at.filter->status().state, "off");
    LAPILLI_CHECK_EQ(at.filter->status().doh_rules, 12u);
    LAPILLI_CHECK_EQ(at.filter->add_rule("a.example", "r", 61, "me").error, "ttl_minutes は 1〜60 の整数 (省略で期限なし)");
    LAPILLI_CHECK_EQ(at.filter->add_rule("a b", "r", std::nullopt, "me").status, 400);
    LAPILLI_CHECK_EQ(at.filter->add_rule("x.good.example", "r", std::nullopt, "me").error,
                     "許可の一覧 (dns_filter.allowed_domains) の good.example に当たるので効かない");
    const auto ends = at.filter->add_rule("b.example", "r", 10, "me");
    const auto stays = at.filter->add_rule("a.example", "r", std::nullopt, "me");
    LAPILLI_CHECK_EQ(at.filter->add_rule("*.A.example", "r", std::nullopt, "me").existing->id, stays.entry->id);
    LAPILLI_CHECK_EQ(at.filter->add_rule("c.example", "r", std::nullopt, "me").error, "規則は 2 件まで");
    LAPILLI_CHECK_EQ(at.filter->rules().rules.at(0).id, stays.entry->id);
    const auto file = lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(at.dir.file("rules.json")), 1u << 20));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(file["rules"][0]),
                     lapilli::json::stringify(lapilli::json::parse(R"({"id":"00000000-0000-4000-8000-000000000001","domain":"b.example","reason":"r","created_by":"me",
                         "created_at":"2026-01-01T00:00:00.000Z","expires_at":"2026-01-01T00:10:00.000Z"})")));
    LAPILLI_CHECK(file["rules"][1]["expires_at"].is_null());
    LAPILLI_CHECK(at.filter->remove_rule(ends.entry->id).entry.has_value());
    LAPILLI_CHECK_EQ(at.filter->remove_rule(ends.entry->id).error, "その規則は無い");

    // Another filter reads the same file.
    Fixture next;
    next.document["dns_filter"]["rules_file"] = at.dir.file("rules.json");
    next.filter->reconcile();
    LAPILLI_CHECK_EQ(next.filter->rules().rules.at(0).value, "a.example");
}
