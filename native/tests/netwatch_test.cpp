// Domain: network-watch
// Stage 5h: the traffic watch (src/netwatch/*.test.ts). Expected values are the Node tests' own.
#include "netwatch/blocks.hpp"
#include "netwatch/list_view.hpp"
#include "netwatch/netwatch.hpp"
#include "support/test_support.hpp"

#include <lapilli/test/check.hpp>
#include <lapilli/text.hpp>

#include <condition_variable>
#include <map>
#include <thread>

using namespace excubitor;
using namespace excubitor::netwatch;
using lapilli::Json;

namespace {

/** One line of tshark with these columns (the order is that of -e). */
std::string line(const std::map<int, std::string>& columns) {
    std::string out;
    for (int i = 0; i < 22; ++i) {
        if (i > 0) out += '\t';
        if (const auto found = columns.find(i); found != columns.end()) out += found->second;
    }
    return out;
}
enum Column { time_at, protocols, ip_src, ip_dst, ip6_src, ip6_dst, tcp_dst, udp_src, udp_dst, syn, ack, dns_response, dns_name, dns_a, dns_aaaa, sni, host, src_country,
              dst_country, src_country6, dst_country6, tcp_src };

Observation seen(const std::string& kind, const std::string& remote, long long at_ms, std::optional<int> port = 443) {
    Observation out;
    out.kind = kind;
    out.remote = remote;
    out.at_ms = at_ms;
    out.port = port;
    return out;
}

/** A catalog with the defaults of its schema and these changes under `netwatch`. */
Json catalog(const std::function<void(Json& netwatch)>& change = {}) {
    Json out = lapilli::json::parse(R"({"netwatch":{"enabled":true,"capture_filter":"","name_resolution":"g","home_country":"JP","max_destinations":100,
        "dns_ttl_sec":3600,"restart_after_min":60,"retry_after_sec":30,
        "overlay":{"file":"","max_rows":12,"include":"public","interval_sec":2},
        "detect":{"owner_poll_sec":2,"allowed_ports":[53,80,443,853],"trusted_domains":["Trusted.example."]},
        "block":{"enabled":true,"file":"blocks.json","status_file":"status.json","max_entries":2,"default_ttl_min":60,"max_ttl_min":120,
                 "protected_addresses":["198.51.100.0/24"],"protected_programs":["Keep.exe"]}}})");
    if (change) change(out["netwatch"]);
    return out;
}

std::string error_of(const std::function<void()>& work) {
    try {
        work();
        return "ok";
    } catch (const std::exception& error) {
        return error.what();
    }
}

} // namespace

LAPILLI_TEST("addresses: family, scope and the shortest spelling") {
    const std::map<std::string, std::string> scopes{
        {"192.168.1.1", "private"},   {"172.16.0.1", "private"},   {"172.32.0.1", "public"},   {"100.100.1.1", "private"}, {"127.0.0.1", "loopback"},
        {"169.254.1.1", "link-local"}, {"224.0.0.251", "multicast"}, {"0.0.0.0", "unspecified"}, {"8.8.8.8", "public"},      {"::1", "loopback"},
        {"fe80::1", "link-local"},     {"fe80::1%eth0", "link-local"}, {"fd00::1", "private"},  {"ff02::fb", "multicast"},  {"::ffff:192.168.1.1", "private"},
        {"2001:4860:4860::8888", "public"}};
    for (const auto& [address, scope] : scopes) LAPILLI_CHECK_EQ(std::string(scope_name(address_scope(address).value())), scope);
    for (const char* text : {"example.com", "1.2.3", "1.2.3.256", "01.2.3.4", "1::2::3", "1:2:3:4:5:6:7:8:9", "1:2:3:4:5:6:7::8:9", "fe80::1%", "12345::", ":1:2:3:4:5:6:7"}) {
        LAPILLI_CHECK_EQ(ip_family(text), 0);
    }
    LAPILLI_CHECK_EQ(ip_family("::ffff:1.2.3.4"), 6);
    LAPILLI_CHECK_EQ(format_ipv6(*parse_ipv6("2001:DB8:0:0:1:0:0:0")), "2001:db8:0:0:1::");
    LAPILLI_CHECK_EQ(format_ipv6(*parse_ipv6("0:0:0:0:0:0:0:0")), "::");
    LAPILLI_CHECK_EQ(format_ipv6(*parse_ipv6("1:0:2:3:4:5:6:7")), "1:0:2:3:4:5:6:7");
}

LAPILLI_TEST("ranges: an address inside means the range, and two overlap or not") {
    LAPILLI_CHECK_EQ(parse_cidr(" 203.0.113.77/24 ")->text, "203.0.113.0/24");
    LAPILLI_CHECK_EQ(parse_cidr("203.0.113.77")->text, "203.0.113.77/32");
    LAPILLI_CHECK_EQ(parse_cidr("2001:db8:1::5/33")->text, "2001:db8::/33");
    LAPILLI_CHECK_EQ(parse_cidr("10.0.0.0/0")->text, "0.0.0.0/0");
    for (const char* text : {"1.2.3.4/33", "::1/129", "1.2.3.4/", "1.2.3.4/a", "1.2.3.4/8/8", "fe80::1%eth0/64", "name/8", ""}) LAPILLI_CHECK(!parse_cidr(text));
    LAPILLI_CHECK(overlaps(*parse_cidr("10.0.0.0/8"), *parse_cidr("10.255.255.255")));
    LAPILLI_CHECK(!overlaps(*parse_cidr("10.0.0.0/8"), *parse_cidr("11.0.0.0")));
    LAPILLI_CHECK(!overlaps(*parse_cidr("::/0"), *parse_cidr("10.0.0.0/8")));
}

LAPILLI_TEST("a TLS hello gives the address, port, name and country") {
    const auto tls = parse_tshark_line(line({{time_at, "1793411297.250000000"}, {protocols, "eth:ethertype:ip:tcp:tls"}, {ip_src, "192.168.1.10"},
                                             {ip_dst, "142.250.196.110"}, {tcp_src, "51234"}, {tcp_dst, "443"}, {sni, "WWW.Example.COM."}, {dst_country, "us"}}));
    LAPILLI_CHECK_EQ(tls->kind, "tls");
    LAPILLI_CHECK_EQ(tls->at_ms, 1793411297250);
    LAPILLI_CHECK_EQ(tls->remote, "142.250.196.110");
    LAPILLI_CHECK_EQ(tls->port.value(), 443);
    LAPILLI_CHECK_EQ(tls->server_name.value(), "www.example.com");
    LAPILLI_CHECK_EQ(tls->country.value(), "US");
    LAPILLI_CHECK_EQ(tls->local->transport, "tcp");
    LAPILLI_CHECK_EQ(tls->local->port, 51234);

    const auto quic = parse_tshark_line(line({{time_at, "1"}, {protocols, "eth:ethertype:ipv6:udp:quic:tls"}, {ip6_dst, "2001:db8::1"}, {udp_dst, "443"}, {sni, "v.example.net"}}));
    LAPILLI_CHECK_EQ(quic->kind, "quic");
    LAPILLI_CHECK_EQ(quic->remote, "2001:db8::1");
    LAPILLI_CHECK(!quic->local);
}

LAPILLI_TEST("a DNS answer, a plain request, a new connection, and lines without a meaning") {
    const auto dns = parse_tshark_line(line({{time_at, "2"}, {ip_src, "8.8.8.8"}, {ip_dst, "192.168.1.10"}, {udp_src, "53"}, {udp_dst, "50000"}, {dns_response, "1"},
                                             {dns_name, "cdn.example.org"}, {dns_a, "203.0.113.5,203.0.113.6"}, {dns_aaaa, "2001:db8::5"}, {src_country, "US"}, {dst_country, "JP"}}));
    LAPILLI_CHECK_EQ(dns->remote, "8.8.8.8");
    LAPILLI_CHECK_EQ(dns->port.value(), 53);
    LAPILLI_CHECK_EQ(dns->country.value(), "US");
    LAPILLI_CHECK_EQ(dns->local->port, 50000);
    LAPILLI_CHECK(dns->dns->addresses == std::vector<std::string>({"203.0.113.5", "203.0.113.6", "2001:db8::5"}));

    const auto http = parse_tshark_line(line({{time_at, "3"}, {ip_dst, "198.51.100.7"}, {tcp_dst, "80"}, {host, "Plain.Example.com:8080"}}));
    LAPILLI_CHECK_EQ(http->kind, "http");
    LAPILLI_CHECK_EQ(http->server_name.value(), "plain.example.com");
    const auto connection = parse_tshark_line(line({{time_at, "4"}, {ip_dst, "198.51.100.8"}, {tcp_dst, "22"}, {syn, "True"}, {ack, "False"}, {dst_country, "Unknown"}}));
    LAPILLI_CHECK_EQ(connection->kind, "syn");
    LAPILLI_CHECK(!connection->country);

    LAPILLI_CHECK(!parse_tshark_line(line({{time_at, "5"}, {ip_dst, "198.51.100.8"}, {syn, "1"}, {ack, "1"}})));
    LAPILLI_CHECK(!parse_tshark_line(line({{ip_dst, "198.51.100.8"}, {syn, "1"}, {ack, "0"}})));
    LAPILLI_CHECK(!parse_tshark_line(line({{time_at, "6"}, {syn, "1"}, {ack, "0"}})));
    LAPILLI_CHECK(!parse_tshark_line(""));
}

LAPILLI_TEST("tshark never asks a DNS server itself") {
    const auto args = tshark_args("Wi-Fi", "tcp", "g");
    LAPILLI_CHECK_EQ(args[1], "Wi-Fi");
    LAPILLI_CHECK_EQ(args[args.size() - 1], "tcp.srcport");
    LAPILLI_CHECK_EQ(args.size(), 21u + 22 * 2);
    LAPILLI_CHECK(error_of([] { (void)tshark_args("1", "tcp", "n"); }).find("name_resolution") != std::string::npos);
    LAPILLI_CHECK(error_of([] { (void)tshark_args(" ", "tcp", "g"); }).find("interface") != std::string::npos);
}

LAPILLI_TEST("destinations: put together by address, named by DNS, the oldest dropped") {
    Destinations all(2, "JP", 1000);
    auto first = seen("syn", "203.0.113.5", 10);
    first.country = "US";
    (void)all.apply(first);
    auto second = seen("tls", "203.0.113.5", 20);
    second.server_name = "x.example";
    const Destination merged = *all.apply(second);
    LAPILLI_CHECK_EQ(merged.country.value(), "US");
    LAPILLI_CHECK_EQ(merged.locality, "foreign");
    LAPILLI_CHECK(merged.kinds == std::vector<std::string>({"syn", "tls"}));
    LAPILLI_CHECK_EQ(merged.first_seen_ms, 10);
    LAPILLI_CHECK_EQ(merged.packets, 2);
    LAPILLI_CHECK_EQ(all.public_observed, 2);
    LAPILLI_CHECK_EQ(all.public_without_country, 1);
    all.set_home_country("US");
    LAPILLI_CHECK_EQ(all.list()[0].locality, "domestic");

    for (const long long pid : {1, 2, 3, 4, 5, 2}) all.add_owner("203.0.113.5", {pid, "p", std::nullopt});
    all.add_owner("198.51.100.1", {9, std::nullopt, std::nullopt});
    std::vector<long long> pids;
    const auto listed = all.list();
    for (const auto& owner : listed[0].owners) pids.push_back(owner.pid);
    LAPILLI_CHECK(pids == std::vector<long long>({2, 5, 4, 3}));

    auto answer = seen("dns", "8.8.8.8", 30, 53);
    answer.dns = DnsAnswer{"api.example.com", {"203.0.113.7"}};
    LAPILLI_CHECK(all.apply(answer)->domains.empty());
    LAPILLI_CHECK_EQ(all.apply(seen("syn", "203.0.113.7", 40))->domains[0], "api.example.com");
    LAPILLI_CHECK_EQ(all.list().size(), 2u);
    LAPILLI_CHECK_EQ(all.list()[0].remote, "203.0.113.7");
    LAPILLI_CHECK(all.apply(seen("syn", "not-an-ip", 50)) == nullptr);
}

LAPILLI_TEST("the names of an address: newest first, and gone after a while") {
    DnsNames names(2, 1000);
    names.record({"a.example", {"203.0.113.5"}}, 0);
    names.record({"b.example", {"203.0.113.5"}}, 100);
    LAPILLI_CHECK(names.names_of("203.0.113.5", 200) == std::vector<std::string>({"b.example", "a.example"}));
    LAPILLI_CHECK(names.names_of("203.0.113.5", 1200).empty());
    names.record({"c", {"192.0.2.2"}}, 200);
    names.record({"d", {"203.0.113.5"}}, 300);
    names.record({"e", {"192.0.2.3"}}, 400);
    LAPILLI_CHECK(names.names_of("192.0.2.2", 400).empty());
    LAPILLI_CHECK_EQ(names.names_of("203.0.113.5", 400).size(), 3u);
}

LAPILLI_TEST("suspicious: no name or an unusual port, never being abroad") {
    const SuspicionPolicy policy{{53, 80, 443}, {"trusted.example"}};
    Destination destination;
    destination.kinds = {"tls"};
    destination.ports = {443};
    destination.domains = {"a.example"};
    destination.locality = "foreign";
    LAPILLI_CHECK(assess(destination, policy).reasons.empty());
    destination.ports = {443, 8443};
    LAPILLI_CHECK(assess(destination, policy).reasons == std::vector<std::string>({"unusual-port"}));
    destination.domains = {"x.trusted.example"};
    LAPILLI_CHECK(assess(destination, policy).reasons.empty());
    destination.domains.clear();
    LAPILLI_CHECK(assess(destination, policy).reasons == std::vector<std::string>({"direct-ip", "unusual-port"}));
    destination.owners = {{1, "a", "memoria"}, {2, "b", "memoria"}};
    LAPILLI_CHECK(assess(destination, policy).services == std::vector<std::string>({"memoria"}));
    LAPILLI_CHECK(assess(destination, policy).reasons.empty());
    destination.owners.push_back({3, "c", std::nullopt});
    LAPILLI_CHECK_EQ(assess(destination, policy).reasons.size(), 2u);
    destination.kinds = {"dns"};
    LAPILLI_CHECK(assess(destination, policy).reasons.empty());
}

LAPILLI_TEST("owners: the very connection, else the only process of the port, else a wait") {
    const std::string netstat = "\r\n  アクティブな接続\r\n\r\n  プロトコル  ローカル アドレス  外部アドレス  状態  PID\r\n"
                                "  TCP    192.168.1.10:51000   203.0.113.5:443   ESTABLISHED   40\r\n"
                                "  TCP    192.168.1.10:51000   203.0.113.6:443   ESTABLISHED   41\r\n"
                                "  TCP    0.0.0.0:135          0.0.0.0:0         LISTENING     900\r\n"
                                "  TCP    [2001:db8::9%12]:51001  [2001:db8::1]:443  ESTABLISHED  42\r\n"
                                "  UDP    0.0.0.0:5353         *:*                             43\r\n"
                                "  UDP    [::]:5353            *:*                             44\r\n";
    const auto rows = parse_netstat(netstat);
    LAPILLI_CHECK_EQ(rows.size(), 6u);
    ConnectionTable table(rows);
    LAPILLI_CHECK_EQ(table.owner_of({"tcp", 51000}, "203.0.113.6").value(), 41);
    LAPILLI_CHECK(!table.owner_of({"tcp", 51000}, "203.0.113.7"));
    LAPILLI_CHECK_EQ(table.owner_of({"tcp", 51001}, "2001:DB8::7").value(), 42);
    LAPILLI_CHECK(!table.owner_of({"udp", 5353}, "224.0.0.251"));

    const OwnerResolver resolver({{40, 30, "chrome.exe"}, {30, 20, "node.exe"}, {20, 1, "excubitor.exe"}, {50, 50, std::nullopt}}, {{"memoria", 30}, {"excubitor", 20}});
    LAPILLI_CHECK_EQ(resolver.resolve(40).service.value(), "memoria");
    LAPILLI_CHECK_EQ(resolver.resolve(20).service.value(), "excubitor");
    LAPILLI_CHECK(!resolver.resolve(50).service);

    Destinations all(10, "JP", 1000);
    (void)all.apply(seen("syn", "203.0.113.5", 1));
    OwnerAttribution owners(100, 2);
    owners.observe(all, "203.0.113.5", {"tcp", 51000}, 0);
    LAPILLI_CHECK_EQ(owners.waiting(), 1u);
    owners.refresh(all, ConnectionTable(rows), resolver, 50);
    LAPILLI_CHECK_EQ(all.list()[0].owners[0].name.value(), "chrome.exe");
    owners.observe(all, "203.0.113.5", {"tcp", 9}, 50);
    owners.refresh(all, ConnectionTable({}), resolver, 100);
    LAPILLI_CHECK_EQ(owners.waiting(), 1u);
    owners.refresh(all, ConnectionTable({}), resolver, 150);
    LAPILLI_CHECK_EQ(owners.expired, 1);
    LAPILLI_CHECK_EQ(owners.attributed, 1);
}

LAPILLI_TEST("the list for Tela") {
    const auto item = [](const std::string& remote, const char* country, const char* locality, const char* domain, long long last) {
        AssessedDestination out;
        out.destination.remote = remote;
        if (country != nullptr) out.destination.country = country;
        out.destination.locality = locality;
        if (domain != nullptr) out.destination.domains = {domain};
        out.destination.ports = {443};
        out.destination.last_seen_ms = last;
        return out;
    };
    NetwatchSnapshot snapshot;
    snapshot.status.state = "running";
    snapshot.public_observed = 3;
    snapshot.public_without_country = 1;
    snapshot.attribution.state = "running";
    auto service = item("203.0.113.99", "US", "foreign", "x.example", 60);
    service.services = {"memoria"};
    auto local = item("192.168.1.1", nullptr, "local", nullptr, 50);
    local.destination.scope = Scope::private_net;
    auto direct = item("2001:db8::1", "DE", "foreign", nullptr, 20);
    direct.destination.ports.clear();
    direct.destination.owners = {{77, std::nullopt, std::nullopt}};
    direct.reasons = {"direct-ip"};
    auto abroad = item("203.0.113.5", "US", "foreign", "x.example", 10);
    abroad.destination.owners = {{40, "chrome.exe", std::nullopt}, {41, std::nullopt, std::nullopt}};
    snapshot.destinations = {service, local, item("192.0.2.9", nullptr, "unknown", nullptr, 40), item("198.51.100.1", "JP", "domestic", "jp\t.example", 30), direct, abroad};
    const auto at = [](long long ms) { return "t" + std::to_string(ms); };
    LAPILLI_CHECK_EQ(render_list_view(snapshot, 10, true, at),
                     "TELA_LIST_VIEW 1\ntitle\tExcubitor 通信先\nstatus\t怪しい 1 件 / 国外 2 件 (サービス 1 件を除外)\n"
                     "row\talert\tIP直接\tDE\tpid 77\t(ドメイン不明)\t[2001:db8::1]\tt20\n"
                     "row\talert\t国外\tUS\tchrome.exe +1\tx.example\t203.0.113.5:443\tt10\n"
                     "row\tmuted\t-\t??\t?\t(ドメイン不明)\t192.0.2.9:443\tt40\n"
                     "row\tnormal\t-\tJP\t?\tjp .example\t198.51.100.1:443\tt30\n");
    const std::string short_one = render_list_view(snapshot, 1, false, at);
    LAPILLI_CHECK_EQ(lapilli::text::split(short_one, '\n').size(), 5u);

    snapshot.destinations.clear();
    snapshot.public_without_country = 3;
    snapshot.attribution = {"failed", "接続表 (netstat -ano) を読めなかった", std::nullopt, 0, 0, 0};
    const std::string status = render_list_view(snapshot, 5, true, at);
    LAPILLI_CHECK(status.find("GeoIP") != std::string::npos);
    LAPILLI_CHECK(status.find("送信元不明 (接続表") != std::string::npos);
    snapshot.status.state = "backoff";
    snapshot.status.reason = std::string(5000, 'x');
    LAPILLI_CHECK(render_list_view(snapshot, 5, true, at).find("status\tcapture backoff: xxx") != std::string::npos);
    LAPILLI_CHECK(render_list_view(snapshot, 5, true, at).size() < 4200);
}

namespace {

struct FakeChild final : CaptureChild {
    struct Shared {
        std::vector<std::string> events;
        std::string start_error;
        std::vector<std::string> errors;
        process::LineChildOptions last;
    };
    FakeChild(Shared& given, process::LineChildOptions options) : shared(given) { shared.last = std::move(options); }
    void start() override {
        shared.events.push_back("start");
        if (!shared.start_error.empty()) throw std::runtime_error(shared.start_error);
    }
    void stop() override { shared.events.push_back("stop"); }
    std::optional<long long> pid() const override { return 7; }
    std::vector<std::string> error_tail() const override { return shared.errors; }
    Shared& shared;
};

struct CaptureFixture {
    FakeChild::Shared child;
    long long now = 1000;
    int starts = 0;
    CaptureSettings settings;
    Capture capture{{[this](process::LineChildOptions options) { return std::make_unique<FakeChild>(child, std::move(options)); },
                     [this](int generation, const std::string&) { (void)capture.line(generation); },
                     [this](int generation, const process::LineChildExit& exit) { capture.exited(generation, exit); }, [this] { ++starts; }, [this] { return now; },
                     [](int, const std::string&, const Json&) {}}};

    CaptureFixture() {
        settings.executable = "tshark";
        settings.args = {"-i", "1"};
        settings.restart_after_ms = 60000;
        settings.retry_after_ms = 30000;
    }
    void step() { capture.reconcile(settings, {}); }
};

} // namespace

LAPILLI_TEST("capture: an unexpected end waits, then starts anew") {
    CaptureFixture at;
    at.step();
    LAPILLI_CHECK_EQ(at.capture.status().state, "running");
    LAPILLI_CHECK_EQ(at.capture.status().pid.value(), 7);
    at.child.errors = {"first", "no permission"};
    at.child.last.on_exit({2, ""});
    LAPILLI_CHECK_EQ(at.capture.status().state, "backoff");
    LAPILLI_CHECK_EQ(at.capture.status().reason.value(), "tshark が終了した (code=2 signal=null): no permission");
    LAPILLI_CHECK_EQ(at.capture.status().error_tail.size(), 2u);
    LAPILLI_CHECK_EQ(at.capture.take_finished().size(), 1u);
    at.now += 29999;
    at.step();
    LAPILLI_CHECK_EQ(at.starts, 1);
    at.now += 1;
    at.step();
    LAPILLI_CHECK_EQ(at.starts, 2);
    LAPILLI_CHECK_EQ(at.capture.status().state, "running");
}

LAPILLI_TEST("capture: changed settings and the hourly restart wait for the old one's end") {
    CaptureFixture at;
    at.step();
    at.settings.args = {"-i", "2"};
    at.step();
    LAPILLI_CHECK_EQ(at.starts, 1);
    const auto late = at.child.last.on_line;
    at.child.last.on_exit({std::nullopt, "SIGTERM"});
    LAPILLI_CHECK_EQ(at.capture.status().state, "starting");
    at.step();
    LAPILLI_CHECK_EQ(at.starts, 2);
    LAPILLI_CHECK_EQ(at.child.last.args[1], "2");
    late("a line of the old one");
    at.now += 60000;
    at.step();
    LAPILLI_CHECK(at.child.events == std::vector<std::string>({"start", "stop", "start", "stop"}));
}

LAPILLI_TEST("capture: no start, no settings, bad settings, the end") {
    CaptureFixture at;
    at.child.start_error = "spawn tshark ENOENT";
    at.step();
    LAPILLI_CHECK_EQ(at.capture.status().state, "backoff");
    LAPILLI_CHECK_EQ(at.capture.status().reason.value(), "tshark を起動できない: spawn tshark ENOENT");
    at.child.start_error.clear();
    at.capture.reconcile(std::nullopt, "netwatch.enabled=false");
    LAPILLI_CHECK_EQ(at.capture.status().state, "disabled");
    at.step();
    at.capture.fail("設定が不正: x");
    at.child.last.on_exit({0, ""});
    LAPILLI_CHECK_EQ(at.capture.status().state, "failed");
    LAPILLI_CHECK_EQ(at.capture.status().reason.value(), "設定が不正: x");
    at.step();
    at.capture.stop();
    LAPILLI_CHECK_EQ(at.capture.status().reason.value(), "stopped");
    LAPILLI_CHECK(!at.capture.status().pid);
    at.child.last.on_exit({0, ""});
    LAPILLI_CHECK_EQ(at.capture.status().state, "disabled");
}

LAPILLI_TEST("a child is read line by line, and its errors apart") {
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> lines;
    std::optional<process::LineChildExit> ended;
    process::LineChildOptions options;
#ifdef _WIN32
    options.program = "cmd.exe";
    options.args = {"/d", "/c", "echo one& echo two& echo wrong 1>&2& exit 3"};
#else
    options.program = "sh";
    options.args = {"-c", "echo one; printf 'two\\r\\nlast'; echo wrong >&2; exit 3"};
#endif
    options.on_line = [&](const std::string& text) {
        std::lock_guard lock(mutex);
        lines.push_back(lapilli::text::js_trim(text));
    };
    options.on_exit = [&](const process::LineChildExit& exit) {
        std::lock_guard lock(mutex);
        ended = exit;
        changed.notify_all();
    };
    process::LineChild child(options);
    child.start();
    std::unique_lock lock(mutex);
    LAPILLI_CHECK(changed.wait_for(lock, std::chrono::seconds(30), [&] { return ended.has_value(); }));
    LAPILLI_CHECK_EQ(ended->code.value(), 3);
    LAPILLI_CHECK_EQ(lines[0], "one");
    LAPILLI_CHECK_EQ(lines[1], "two");
    LAPILLI_CHECK_EQ(child.error_tail().at(0), "wrong");
    LAPILLI_CHECK(child.pid().value() > 0);

    process::LineChildOptions missing = options;
    missing.program = "no-such-program-here";
    LAPILLI_CHECK_EQ(error_of([&] { process::LineChild(missing).start(); }), "spawn no-such-program-here ENOENT");
}

LAPILLI_TEST("a child that goes on is ended") {
    std::atomic<int> exits{0};
    process::LineChildOptions options;
#ifdef _WIN32
    options.program = "ping.exe";
    options.args = {"-n", "100", "127.0.0.1"};
#else
    options.program = "sh";
    options.args = {"-c", "sleep 100 & sleep 100"};
#endif
    options.on_line = [](const std::string&) {};
    options.on_exit = [&](const process::LineChildExit&) { ++exits; };
    const auto started = std::chrono::steady_clock::now();
    {
        process::LineChild stopped(options);
        stopped.start();
        stopped.stop();
        process::LineChild dropped(options);
        dropped.start();
    }
    LAPILLI_CHECK_EQ(exits.load(), 2);
    LAPILLI_CHECK(std::chrono::steady_clock::now() - started < std::chrono::seconds(30));
}

LAPILLI_TEST("the watch: settings, lines, owners and the list follow each other") {
    test::TempDir dir;
    test::FakeEnv env({{"EXCUBITOR_NETWATCH_INTERFACE", "Wi-Fi"}});
    FakeChild::Shared child;
    Json document = catalog([](Json& config) { config["overlay"]["file"] = "list.telalist"; });
    bool broken = false;
    NetwatchOptions options;
    options.catalog = [&] { return document; };
    options.env = &env;
    options.root = dir.str();
    options.now_ms = [] { return 5000LL; };
    options.log = [](int, const std::string&, const Json&) {};
    options.create = [&](process::LineChildOptions given) { return std::make_unique<FakeChild>(child, std::move(given)); };
    options.read_connections = [&](const std::atomic<bool>&) -> std::optional<std::string> {
        if (broken) return std::nullopt;
        return "TCP 10.0.0.2:5000 203.0.113.5:443 ESTABLISHED 40";
    };
    options.processes = [] { return std::vector<ProcessRow>{{40, 30, "chrome.exe"}, {30, 1, "other.exe"}}; };
    options.service_roots = [] { return std::vector<ServiceRoot>{{"memoria", 99}}; };
    options.own_pid = 98;
    options.windows = true;
    options.reconcile_every = std::chrono::milliseconds(20);
    Netwatch watch(std::move(options));
    LAPILLI_CHECK_EQ(watch.snapshot().status.state, "disabled");
    LAPILLI_CHECK(!watch.snapshot().home_country);
    watch.record_dns({"early.example", {"203.0.113.5"}});

    const auto wait_for = [](const std::function<bool()>& ready) {
        for (int i = 0; i < 500 && !ready(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return ready();
    };
    watch.start();
    LAPILLI_CHECK(wait_for([&] { return watch.snapshot().status.state == "running"; }));
    child.last.on_line("junk");
    child.last.on_line(line({{time_at, "4"}, {ip_dst, "203.0.113.5"}, {tcp_dst, "443"}, {tcp_src, "5000"}, {syn, "1"}, {ack, "0"}}));
    LAPILLI_CHECK_EQ(watch.snapshot().unparsed_lines, 1);
    LAPILLI_CHECK_EQ(watch.snapshot().home_country.value(), "JP");
    LAPILLI_CHECK(watch.snapshot().destinations.at(0).reasons == std::vector<std::string>({"direct-ip"}));
    LAPILLI_CHECK(wait_for([&] { return watch.snapshot().attribution.attributed == 1; }));
    LAPILLI_CHECK_EQ(watch.snapshot().destinations.at(0).destination.owners.at(0).name.value(), "chrome.exe");
    const auto list = [&dir] {
        const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(dir.file("list.telalist")), 1u << 20);
        return file.bytes;
    };
    LAPILLI_CHECK(wait_for([&] { return list().find("chrome.exe") != std::string::npos; }));
    watch.stop();
    LAPILLI_CHECK(list().find("status\tcapture disabled: stopped") != std::string::npos);
}

LAPILLI_TEST("settings: why nothing is captured, and what is captured") {
    test::FakeEnv env;
    const auto reason = [&env](const Json& document) { return resolve_settings(document, env, "/work").disabled_reason; };
    LAPILLI_CHECK_EQ(reason(catalog([](Json& config) { config["enabled"] = false; })), "netwatch.enabled=false");
    LAPILLI_CHECK_EQ(reason(catalog()), "EXCUBITOR_NETWATCH_INTERFACE 未設定");
    env.set("EXCUBITOR_NETWATCH_INTERFACE", " 4 ");
    env.set("EXCUBITOR_NETWATCH_TSHARK", "C:\\Wireshark\\tshark.exe");
    const auto settings = resolve_settings(catalog(), env, "/work");
    LAPILLI_CHECK_EQ(settings.capture->executable, "C:\\Wireshark\\tshark.exe");
    LAPILLI_CHECK_EQ(settings.capture->args[1], "4");
    LAPILLI_CHECK_EQ(settings.capture->args[4], kDefaultCaptureFilter);
    LAPILLI_CHECK_EQ(settings.capture->restart_after_ms, 3600000);
    LAPILLI_CHECK(settings.policy.trusted_domains == std::vector<std::string>({"trusted.example"}));
    LAPILLI_CHECK(settings.overlay.file.empty());
    LAPILLI_CHECK(error_of([&] { (void)resolve_settings(catalog([](Json& config) { config["name_resolution"] = "N"; }), env, "/work"); }) != "ok");
}

LAPILLI_TEST("blocks: what may never be blocked") {
    const auto protection = build_protection({"198.51.100.0/24"}, {" Keep.exe "}, {"C:\\Excubitor\\.\\excubitor-backend.exe"});
    const auto refusal = [&](const std::string& kind, const std::string& value) { return check_block_target(kind, value, protection).refusal; };
    LAPILLI_CHECK_EQ(check_block_target("address", "203.0.113.9/24", protection).value, "203.0.113.0/24");
    LAPILLI_CHECK_EQ(refusal("address", "203.0.0.0/7"), "範囲が広すぎる (IPv4 は /8 以上)");
    LAPILLI_CHECK_EQ(refusal("address", "2001::/31"), "範囲が広すぎる (IPv6 は /32 以上)");
    LAPILLI_CHECK_EQ(refusal("address", "198.51.100.7"), "守る範囲 198.51.100.0/24 と重なる");
    LAPILLI_CHECK_EQ(refusal("address", "100.64.0.1"), "守る範囲 100.64.0.0/10 と重なる");
    LAPILLI_CHECK_EQ(refusal("address", "::ffff:1.2.3.4"), "守る範囲 ::ffff:0:0/96 と重なる");
    LAPILLI_CHECK(!refusal("address", "example.com").empty());
    LAPILLI_CHECK_EQ(check_block_target("program", "c:\\Games/x//y.EXE", protection).value, "c:\\Games\\x\\y.EXE");
    for (const char* path : {"x.exe", "\\\\host\\share\\x.exe", "C:x.exe", "C:\\a\\*.exe", "%WINDIR%\\x.exe", "C:\\a\\..\\x.exe", "C:\\a.txt", ""}) {
        LAPILLI_CHECK(!refusal("program", path).empty());
    }
    LAPILLI_CHECK_EQ(refusal("program", "D:\\x\\KEEP.exe"), "守るプログラム keep.exe は止めない");
    LAPILLI_CHECK_EQ(refusal("program", "C:\\Windows\\System32\\svchost.exe"), "守るプログラム svchost.exe は止めない");
    LAPILLI_CHECK_EQ(refusal("program", "c:\\excubitor\\excubitor-backend.exe"), "Excubitor 自身が使うプログラムは止めない");
    LAPILLI_CHECK(error_of([] { (void)build_protection({"nope"}, {}, {}); }) != "ok");
}

LAPILLI_TEST("blocks: added, doubled, full, ended, removed, and what the task made of them") {
    test::TempDir dir;
    test::FakeEnv env;
    long long now = 1767225600000;  // 2026-01-01T00:00:00Z
    int id = 0;
    Json document = catalog();
    BlockOptions options;
    options.catalog = [&] { return document; };
    options.env = &env;
    options.root = dir.str();
    options.entries = {[&id] { return "00000000-0000-4000-8000-00000000000" + std::to_string(++id); }, [&now] { return now; }};
    options.log = [](int, const std::string&, const Json&) {};
    options.windows = true;
    Blocks blocks(std::move(options));
    LAPILLI_CHECK_EQ(blocks.overview().reason.value(), "読み込み中");
    LAPILLI_CHECK_EQ(blocks.add("address", "203.0.113.1", "r", std::nullopt, "me").status, 503);
    blocks.reconcile();
    blocks.refresh_status();
    LAPILLI_CHECK_EQ(blocks.overview().state, "ok");
    LAPILLI_CHECK_EQ(blocks.overview().sync->state, "missing");
    LAPILLI_CHECK_EQ(blocks.add("address", "203.0.113.1", "r", 121, "me").error, "ttl_minutes は 1〜120 の整数");
    const auto first = blocks.add("address", "203.0.113.1", "r", std::nullopt, "me");
    LAPILLI_CHECK_EQ(first.entry->expires_at_ms.value(), now + 3600000);
    const auto again = blocks.add("address", "203.0.113.1/32", "r", std::nullopt, "me");
    LAPILLI_CHECK_EQ(again.status, 409);
    LAPILLI_CHECK_EQ(again.existing->id, first.entry->id);
    LAPILLI_CHECK(blocks.add("program", "C:\\a\\x.exe", "r", 10, "me").entry.has_value());
    LAPILLI_CHECK_EQ(blocks.add("address", "203.0.113.2", "r", 10, "me").error, "遮断は 2 件まで");
    LAPILLI_CHECK_EQ(blocks.overview().blocks[0].kind, "program");

    dir.write("status.json", "\xef\xbb\xbf" + std::string(R"({"format":"excubitor-netwatch-firewall-status","version":1,"synced_at":"2026-01-01T00:00:00.000Z",
        "applied":["00000000-0000-4000-8000-000000000001"],"rejected":[{"id":"x","reason":"no"}],"error":null})"));
    blocks.refresh_status();
    const auto sync = blocks.overview().sync;
    LAPILLI_CHECK_EQ(sync->state, "ok");
    LAPILLI_CHECK_EQ(enforcement_of(first.entry->id, sync).state, "applied");
    LAPILLI_CHECK_EQ(enforcement_of("x", sync).reason.value(), "no");
    LAPILLI_CHECK_EQ(enforcement_of("y", sync).state, "pending");

    now += 11 * 60000;
    blocks.reconcile();
    blocks.refresh_status();
    LAPILLI_CHECK_EQ(blocks.overview().sync->state, "stale");
    LAPILLI_CHECK_EQ(blocks.overview().blocks.size(), 1u);
    const auto written = lapilli::json::parse(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(dir.file("blocks.json")), 1u << 20));
    LAPILLI_CHECK_EQ(written["blocks"].size(), 1u);
    LAPILLI_CHECK_EQ(written["blocks"][0]["expires_at"].get<std::string>(), "2026-01-01T01:00:00.000Z");
    LAPILLI_CHECK_EQ(blocks.remove("00000000-0000-4000-8000-00000000000f").status, 404);
    LAPILLI_CHECK(blocks.remove(first.entry->id).entry.has_value());

    document["netwatch"]["block"]["enabled"] = false;
    blocks.reconcile();
    LAPILLI_CHECK_EQ(blocks.overview().state, "disabled");
    LAPILLI_CHECK_EQ(blocks.remove(first.entry->id).error, "netwatch.block.enabled=false");
}

LAPILLI_TEST("a file that cannot be read takes no change and stays as it is") {
    test::TempDir dir;
    const std::string bad = R"({"format":"excubitor-netwatch-blocks","version":1,"blocks":[{"id":"x"}]})";
    dir.write("blocks.json", bad);
    EntryFileFormat format;
    format.format = "excubitor-netwatch-blocks";
    format.list_key = "blocks";
    format.value_key = "value";
    format.kinds = {"address"};
    format.file_name = "遮断ファイル";
    EntryFile file(format, {[] { return std::string("id"); }, [] { return 0LL; }});
    file.use(dir.file("blocks.json"));
    LAPILLI_CHECK_EQ(file.failure().value(), "遮断ファイルを読めない: id が UUID ではない");
    TimedEntry entry;
    entry.kind = "address";
    LAPILLI_CHECK_EQ(file.add(entry, 1000, 5).status, 503);
    file.expire();
    LAPILLI_CHECK_EQ(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(dir.file("blocks.json")), 1u << 20), bad);

    // One that cannot be written keeps the entries as they were.
    dir.write("folder", "a file, no folder");
    file.use(dir.file("folder/blocks.json"));
    if (!file.failure()) LAPILLI_CHECK_EQ(file.add(entry, 1000, 5).status, 503);
    LAPILLI_CHECK(file.list().empty());
}
