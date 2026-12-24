// Domain: intrusion
// Stage 5h: the guard of the public entrance. native/tests/fixtures/intrusion.json holds made-up settings, requests and tunnels
// with what the Node version made of them; the gateway is played byte by byte between a client and an origin of the test.
#include "backend/intrusion_routes.hpp"
#include "common/number_text.hpp"
#include "intrusion/access_log.hpp"
#include "intrusion/gateway.hpp"
#include "common/http_head.hpp"
#include "intrusion/messages.hpp"
#include "intrusion/monitor.hpp"
#include "intrusion/origins.hpp"
#include "intrusion/request_filter.hpp"
#include "intrusion/tunnel_rules.hpp"
#include "security_defense/request_policy.hpp"
#include "support/guard_fixture.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>
#include <lapilli/text.hpp>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <thread>

using namespace excubitor;
using namespace excubitor::intrusion;
using test::access_of;
using test::guard_fixture;
using test::same;
using test::text_of;
namespace asio = boost::asio;
using asio::ip::tcp;

namespace {

std::string error_of(const std::function<void()>& work) {
    try {
        work();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "";
}

/** The tunnels of a made-up Cloudflare. */
struct Tunnels {
    Json now = Json::object();
    Json writes = Json::array();
    bool frozen = false;

    TunnelControl control() {
        TunnelControl out;
        out.read = [this](const std::string& id) {
            if (!now.contains(id)) throw std::runtime_error("no such tunnel");
            return now[id];
        };
        out.write = [this](const std::string& id, const Json& config) {
            Json write = Json::object();
            write["id"] = id;
            write["config"] = config;
            writes.push_back(std::move(write));
            if (!frozen) now[id] = config;
        };
        return out;
    }
};

Json small_config() { return guard_fixture("configs").at(0).at("document"); }

const std::string kTunnel = "a4e50a50-1a8e-4ca0-a4bc-b394e95f1271";

/** Waits for what another thread does. */
bool soon(const std::function<bool()>& done) {
    for (int i = 0; i < 500; ++i) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

bool answerable(const std::string& text) {
    const auto end = text.find("\r\n\r\n");
    if (end == std::string::npos) return false;
    const std::string head = lapilli::text::ascii_lower(text.substr(0, end));
    if (head.find("transfer-encoding: chunked") != std::string::npos) return text.ends_with("0\r\n\r\n");
    return head.find("content-length: 5") == std::string::npos || text.size() >= end + 9;
}

/** Answers every connection with the same bytes once the request is there, then closes it. */
struct ScriptedOrigin {
    explicit ScriptedOrigin(std::string bytes, bool stays = false) : answer(std::move(bytes)), stays_open(stays) {}
    std::string answer;
    bool stays_open;
    asio::io_context io;
    tcp::acceptor acceptor{io, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0)};
    std::mutex mutex;
    std::string received;
    std::atomic<bool> done{false};
    std::atomic<bool> closed{false};
    std::thread thread{[this] { serve(); }};

    ~ScriptedOrigin() {
        done = true;
        boost::system::error_code ec;
        tcp::socket(io).connect(acceptor.local_endpoint(), ec);
        thread.join();
    }
    [[nodiscard]] int port() const { return acceptor.local_endpoint().port(); }
    std::string text() {
        std::lock_guard lock(mutex);
        return received;
    }
    void serve() {
        while (!done) {
            tcp::socket socket(io);
            boost::system::error_code ec;
            acceptor.accept(socket, ec);
            if (done) return;
            std::string mine;
            bool answered = false;
            while (!ec) {
                char bytes[4096];
                const auto size = socket.read_some(asio::buffer(bytes), ec);
                mine.append(bytes, size);
                {
                    std::lock_guard lock(mutex);
                    received = mine;
                }
                if (ec || answered || !answerable(mine)) continue;
                answered = true;
                asio::write(socket, asio::buffer(answer), ec);
                if (!stays_open) socket.shutdown(tcp::socket::shutdown_send, ec);
            }
            closed = true;
        }
    }
};

tcp::socket dial(asio::io_context& io, int port) {
    tcp::socket socket(io);
    socket.connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), static_cast<asio::ip::port_type>(port)));
    return socket;
}

std::string read_to_end(tcp::socket& socket) {
    std::string out;
    boost::system::error_code ec;
    while (!ec) {
        char bytes[4096];
        const auto size = socket.read_some(asio::buffer(bytes), ec);
        out.append(bytes, size);
    }
    return out;
}

/** The status line, the headers whatever their order, and the body without its frame. */
std::string normal(const std::string& answer) {
    const auto end = answer.find("\r\n\r\n");
    if (end == std::string::npos) return answer;
    std::string body = answer.substr(end + 4);
    std::set<std::string> headers;
    std::string first;
    for (const std::string& line : lapilli::text::js_split(answer.substr(0, end), "\r\n")) {
        if (first.empty()) {
            first = line;
            continue;
        }
        const auto colon = line.find(':');
        const std::string name = lapilli::text::ascii_lower(line.substr(0, colon));
        const std::string field = name + line.substr(colon);
        if (field == "transfer-encoding: chunked") {
            std::string whole;
            for (std::size_t at = 0; at < body.size();) {
                const auto size = require_integer<unsigned long>(body.substr(at, body.find("\r\n", at) - at), 16);
                at = body.find("\r\n", at) + 2;
                whole += body.substr(at, size);
                at += size + 2;
            }
            body = whole;
        } else if (name != "date" && field != "content-length: 0") {
            headers.insert(field);
        }
    }
    std::string out = first;
    for (const std::string& header : headers) out += "\n" + header;
    return out + "\n\n" + body;
}

struct FakeGuard final : Guard {
    [[nodiscard]] int rejection_status() const override { return 403; }
    [[nodiscard]] Json status() const override { return Json::object(); }
    [[nodiscard]] bool blocked() const override { return false; }
    void start() override {}
    void stop() override {}
    bool inspect(Access&) override { return true; }
    void response(const Access&, int status) override { last = status; }
    std::atomic<int> last{0};
};

Config config_to(int port) {
    Json document = small_config();
    document["routes"][0]["origin"] = "http://127.0.0.1:" + std::to_string(port);
    return parse_config(document);
}

GatewayOptions gateway_options(const Config& config, Guard& guard) {
    GatewayOptions options;
    options.config = config;
    options.guard = &guard;
    options.now_ms = [] { return 1000LL; };
    options.new_id = [] { return std::string("id"); };
    return options;
}

const std::string kHead = "Host: app.example.com\r\nCF-IPCountry: JP\r\nCF-Connecting-IP: 203.0.113.1\r\n";

/** A site cutoff whose surroundings the test holds. */
struct Site {
    std::mutex mutex;
    std::vector<Incident> saved;
    std::vector<std::string> told;
    std::vector<std::string> warnings;
    int contained = 0;
    int closed = 0;
    bool contain_fails = false;
    bool notify_fails = false;
    bool save_fails = false;
    bool record_fails = false;
    std::optional<Incident> stored;

    MonitorDeps deps() {
        MonitorDeps out;
        out.load = [this] { return stored; };
        out.save = [this](const Incident& incident) {
            std::lock_guard lock(mutex);
            if (save_fails) throw std::runtime_error("disk full");
            saved.push_back(incident);
        };
        out.record = [this](const Access&, int, const Decision&) {
            if (record_fails) throw std::runtime_error("disk full");
        };
        out.contain = [this] {
            std::lock_guard lock(mutex);
            ++contained;
            if (contain_fails) throw std::runtime_error("no answer");
        };
        out.notify = [this](const Incident& incident) {
            std::lock_guard lock(mutex);
            if (notify_fails) throw std::runtime_error("offline");
            told.push_back(incident.containment);
        };
        out.close_connections = [this] { ++closed; };
        out.warn = [this](const std::string& message) {
            std::lock_guard lock(mutex);
            warnings.push_back(message);
        };
        out.now_ms = [] { return 1000LL; };
        out.new_id = [] { return std::string("00000000-0000-4000-8000-000000000001"); };
        out.retry = std::chrono::milliseconds(20);
        return out;
    }
};

} // namespace

LAPILLI_TEST("settings are accepted and refused as in Node") {
    for (const Json& row : guard_fixture("configs")) {
        std::optional<Config> parsed;
        const std::string error = error_of([&] { parsed = parse_config(row.at("document")); });
        if (parsed.has_value() != row.at("accepted").get<bool>()) LAPILLI_CHECK_EQ(row.at("document").dump() + " " + error, "");
        if (parsed) LAPILLI_CHECK_EQ(Json(parsed->allowed_countries).dump(), row.at("allowedCountries").dump());
    }
}

LAPILLI_TEST("without a file nothing is guarded; a named file must be there") {
    const test::TempDir folder;
    LAPILLI_CHECK(!read_config(test::FakeEnv(), folder.str()));
    LAPILLI_CHECK(!error_of([&] { (void)read_config(test::FakeEnv(std::map<std::string, std::string>{{"EXCUBITOR_INTRUSION_CONFIG", "x.json"}}), folder.str()); }).empty());
    lapilli::fs::write_file(lapilli::fs::from_utf8(folder.str() + "/data/intrusion-config.json"), small_config().dump());
    LAPILLI_CHECK_EQ(read_config(test::FakeEnv(), folder.str())->site, "headquarters");
}

LAPILLI_TEST("requests are judged as in Node") {
    Detector detector(parse_config(small_config()));
    for (const Json& step : guard_fixture("detection")) {
        std::optional<std::string> reason;
        if (step.contains("inspect")) reason = detector.inspect(access_of(step["inspect"]), fields::is_true(step, "own"));
        else reason = detector.response(access_of(step["response"]), step["response"]["at"].get<long long>(), step["status"].get<int>());
        const std::string wanted = text_of(step, "reason");
        if (reason.value_or("") != wanted) LAPILLI_CHECK_EQ(step.dump() + " -> " + reason.value_or(""), "");
    }
    for (const Json& row : guard_fixture("categories")) LAPILLI_CHECK_EQ(text_of(row, "path") + " " + route_category(text_of(row, "path")), text_of(row, "path") + " " + text_of(row, "category"));
    for (const Json& row : guard_fixture("decoded")) LAPILLI_CHECK_EQ(decode_path(text_of(row, "path")).value_or("(none)"), fields::text(row, "decoded").value_or("(none)"));
    for (const Json& row : guard_fixture("forwarded")) {
        Access access;
        access.country = text_of(row, "country");
        LAPILLI_CHECK_EQ(forwarded_reason({"JP"}, access), text_of(row, "reason"));
    }
    const Json& sources = guard_fixture("sources");
    const auto ranges = compile_ranges(sources["cidrs"].get<std::vector<std::string>>());
    for (const Json& row : sources["addresses"]) LAPILLI_CHECK_EQ(in_ranges(ranges, text_of(row, "address")), row["matched"].get<bool>());
}

LAPILLI_TEST("a service's own limits refuse as in Node") {
    for (const Json& run : guard_fixture("policies")) {
        security_defense::RequestPolicy policy(security_defense::parse_config(run["document"]));
        LAPILLI_CHECK(policy.handles("app") && !policy.handles("other"));
        for (const Json& row : run["rows"]) {
            const auto decision = row.contains("inspect") ? policy.inspect(access_of(row["inspect"])) : policy.response(access_of(row["response"]), row["status"].get<int>());
            LAPILLI_CHECK_EQ(same(test::decision_json(decision)), same(row["decision"]));
        }
    }
}

LAPILLI_TEST("tunnels are closed and read again") {
    for (const Json& row : guard_fixture("containment")) {
        Tunnels tunnels;
        tunnels.now = row["tunnels"];
        tunnels.frozen = fields::is_true(row, "frozen");
        Json kept = Json::array();
        const std::string error = error_of([&] {
            contain_tunnels(tunnels.control(), parse_config(row["document"]), row["allowed"].get<std::vector<std::string>>(), [&kept](const std::string& id, const Json& before) {
                Json entry = Json::object();
                entry["id"] = id;
                entry["before"] = before;
                kept.push_back(std::move(entry));
            });
        });
        LAPILLI_CHECK_EQ(error, text_of(row, "error"));
        LAPILLI_CHECK_EQ(tunnels.writes.dump(), row["writes"].dump());
        LAPILLI_CHECK_EQ(kept.dump(), row["kept"].dump());
    }
}

LAPILLI_TEST("what gets past the gateway is named") {
    for (const Json& row : guard_fixture("coverage")) {
        Tunnels tunnels;
        tunnels.now[kTunnel] = row["tunnel"];
        Json result;
        const std::string error = error_of([&] { result = verify_coverage(tunnels.control(), parse_config(row["document"]), 9000); });
        LAPILLI_CHECK_EQ(error, text_of(row, "error"));
        LAPILLI_CHECK_EQ(result.dump(), row["result"].dump());
    }
}

LAPILLI_TEST("an existing origin is taken over once and every later change is refused") {
    for (const Json& row : guard_fixture("adoptions")) {
        const test::TempDir folder;
        const std::string file = folder.str() + "/data/approvals.json";
        const auto management = row["management"].get<std::set<std::string>>();
        for (const Json& step : row["results"]) {
            Tunnels tunnels;
            tunnels.now[kTunnel] = step["tunnel"];
            const std::string error = error_of([&] {
                verify_existing_origins(tunnels.control(), parse_config(row["document"]), 9000, OriginApprovals(file), management, fields::is_true(row, "record"));
            });
            LAPILLI_CHECK_EQ(text_of(row, "name") + ": " + error, text_of(row, "name") + ": " + text_of(step, "error"));
            LAPILLI_CHECK_EQ(lapilli::fs::read_file(lapilli::fs::from_utf8(file), 1 << 20).bytes, text_of(step, "stored"));
            LAPILLI_CHECK(tunnels.writes.empty());
        }
    }
    const test::TempDir folder;
    const std::string file = folder.str() + "/approvals.json";
    for (const char* broken : {"invalid", "[]", R"({"version":2,"receipts":{}})", R"({"version":1,"receipts":{"a":{"fingerprint":"x","hashes":[]}}})"}) {
        lapilli::fs::write_file(lapilli::fs::from_utf8(file), broken);
        LAPILLI_CHECK(!error_of([&] { (void)OriginApprovals(file).get("a"); }).empty());
    }
}

LAPILLI_TEST("routes lead only where the catalog says") {
    for (const Json& row : guard_fixture("originTargets")) {
        std::set<std::string> management;
        const std::string error = error_of([&] { management = validate_origin_targets(row["catalog"], parse_config(row["document"]), 9000); });
        LAPILLI_CHECK_EQ(error, text_of(row, "error"));
        if (error.empty()) LAPILLI_CHECK_EQ(Json(management).dump(), row["management"].dump());
    }
}

LAPILLI_TEST("records and messages are Node's, byte for byte") {
    const Json& records = guard_fixture("records");
    const test::TempDir folder;
    const EvidenceLog log(folder.str() + "/logs");
    for (const Json& row : records["decisions"]) {
        const Json& decision = row["decision"];
        log.write(access_of(row["access"]), row["status"].get<int>(), {text_of(decision, "source"), text_of(decision, "action"), text_of(decision, "reason")});
    }
    UserAccessLog visits(write_under(folder.str() + "/logs"), [](const std::string&) {});
    for (const Json& row : records["visitors"]) {
        const Json& headers = row["headers"];
        visits.record(access_of(row["access"]), visitor_of(text_of(headers, "cf-ray"), text_of(headers, "user-agent"), text_of(headers, "accept-language")));
    }
    LAPILLI_CHECK_EQ(visits.status(), "healthy");
    for (const auto& [name, text] : records["lines"].items()) {
        LAPILLI_CHECK_EQ(lapilli::fs::read_file(lapilli::fs::from_utf8(folder.str() + "/logs/" + name), 1 << 20).bytes, text.get<std::string>());
    }
    const Json& messages = guard_fixture("messages");
    Incident incident = Incident::from_json(messages["incident"]);
    LAPILLI_CHECK_EQ(incident.to_json()["persistenceFailed"].dump(), "true");
    LAPILLI_CHECK_EQ(incident_message(incident), messages["incidentText"][0].get<std::string>());
    incident.persistence_failed = false;
    LAPILLI_CHECK_EQ(incident_message(incident), messages["incidentText"][1].get<std::string>());
    LAPILLI_CHECK_EQ(denial_message("hq", access_of(messages["access"]), "exploit_path"), text_of(messages, "denialText"));
}

LAPILLI_TEST("a visit log that cannot be written says so and tries again") {
    bool fails = true;
    int written = 0;
    std::vector<std::string> warnings;
    UserAccessLog visits(
        [&](const std::string&, const std::string&, const std::string&) {
            if (fails) throw std::runtime_error("disk full");
            ++written;
        },
        [&warnings](const std::string& message) { warnings.push_back(message); });
    Access access;
    access.service = "app";
    access.at = 1000;
    visits.record(access, {});
    LAPILLI_CHECK_EQ(visits.status(), "failed");
    LAPILLI_CHECK_EQ(warnings.size(), 1u);
    fails = false;
    visits.record(access, {});
    visits.record(access, {});
    LAPILLI_CHECK_EQ(visits.status(), "healthy");
    LAPILLI_CHECK_EQ(written, 1);
}

LAPILLI_TEST("the gateway gives both sides the bytes Node gives them") {
    for (const Json& row : guard_fixture("gateway")) {
        const auto bytes = [&row](const char* key) {
            std::string out;
            for (const char16_t unit : lapilli::text::to_utf16(text_of(row, key))) out += static_cast<char>(unit);
            return out;
        };
        ScriptedOrigin origin(bytes("origin"));
        Json document = small_config();
        document["enforcement"] = "request-filter";
        if (const Json* extra = fields::member(row, "route")) {
            for (const auto& [key, value] : extra->items()) document["routes"][0][key] = value;
        }
        document["routes"][0]["origin"] = "http://127.0.0.1:" + std::to_string(origin.port());
        const Config config = parse_config(document);
        std::mutex mutex;
        Json seen = Json::array();
        RequestFilterDeps deps;
        deps.record = [&](const Access& access, int status, const Decision& decision) {
            Json entry = Json::object();
            entry["path"] = access.path;
            entry["clientIp"] = access.client_ip;
            entry["country"] = access.country;
            entry["status"] = status;
            entry["decision"] = test::decision_json(decision);
            std::lock_guard lock(mutex);
            seen.push_back(std::move(entry));
        };
        deps.notify = [](const Access&, const std::string&) {};
        deps.warn = [](const std::string&) {};
        deps.now_ms = [] { return 1000LL; };
        RequestFilter filter(config, std::move(deps));
        Gateway gateway(gateway_options(config, filter));
        gateway.start();
        asio::io_context io;
        tcp::socket client = dial(io, gateway.port());
        asio::write(client, asio::buffer(bytes("client")));
        const std::string answer = read_to_end(client);
        gateway.stop();
        filter.stop();
        // The origin reads on until the connection's end reaches it.
        for (int i = 0; i < 200 && !origin.closed && !origin.text().empty(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        const std::string name = text_of(row, "name") + "\n";
        const auto lower = [](std::string text) {
            const auto at = text.find("Content-Length: 0");
            return at == std::string::npos ? text : text.replace(at, 17, "content-length: 0");
        };
        // Only where Node adds the length of an empty body differs.
        std::set<std::string> got;
        std::set<std::string> wanted;
        for (const std::string& line : lapilli::text::js_split(origin.text(), "\r\n")) got.insert(line);
        for (const std::string& line : lapilli::text::js_split(lower(bytes("received")), "\r\n")) wanted.insert(line);
        LAPILLI_CHECK_EQ(name + Json(got).dump(), name + Json(wanted).dump());
        LAPILLI_CHECK_EQ(name + normal(answer), name + normal(bytes("answer")));
        LAPILLI_CHECK_EQ(name + same(seen), name + same(row["records"]));
    }
}

LAPILLI_TEST("one connection carries several requests, and one end ends the other") {
    ScriptedOrigin origin("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok", true);
    FakeGuard guard;
    Gateway gateway(gateway_options(config_to(origin.port()), guard));
    gateway.start();
    asio::io_context io;
    {
        tcp::socket client = dial(io, gateway.port());
        std::string text;
        for (int i = 0; i < 3; ++i) {
            asio::write(client, asio::buffer("GET /" + std::to_string(i) + " HTTP/1.1\r\n" + kHead + "\r\n"));
            const std::size_t before = text.size();
            while (!text.ends_with("ok") || text.size() == before) {
                char bytes[4096];
                text.append(bytes, client.read_some(asio::buffer(bytes)));
            }
            LAPILLI_CHECK(text.find("keep-alive: timeout=5") != std::string::npos);
            LAPILLI_CHECK(origin.text().starts_with("GET /" + std::to_string(i)));
        }
    }
    // The origin says nothing; the client leaves.
    origin.answer = "";
    origin.closed = false;
    {
        tcp::socket client = dial(io, gateway.port());
        asio::write(client, asio::buffer("GET /waiting HTTP/1.1\r\n" + kHead + "\r\n"));
        LAPILLI_CHECK(soon([&] { return origin.text().starts_with("GET /waiting"); }));
    }
    LAPILLI_CHECK(soon([&] { return origin.closed.load(); }));
}

LAPILLI_TEST("an answer flows as it comes, and closing ends what is open") {
    ScriptedOrigin origin("HTTP/1.1 101 Switching Protocols\r\nConnection: Upgrade\r\nUpgrade: websocket\r\n\r\nhi", true);
    FakeGuard guard;
    Gateway gateway(gateway_options(config_to(origin.port()), guard));
    gateway.start();
    asio::io_context io;
    tcp::socket client = dial(io, gateway.port());
    asio::write(client, asio::buffer("GET /ws HTTP/1.1\r\n" + kHead + "Connection: Upgrade\r\nUpgrade: websocket\r\n\r\n"));
    std::string text;
    while (!text.ends_with("hi")) {
        char bytes[4096];
        text.append(bytes, client.read_some(asio::buffer(bytes)));
    }
    LAPILLI_CHECK_EQ(guard.last.load(), 101);
    asio::write(client, asio::buffer(std::string("to the origin")));
    LAPILLI_CHECK(soon([&] { return origin.text().ends_with("to the origin"); }));
    gateway.close_connections();
    (void)read_to_end(client);
    LAPILLI_CHECK(soon([&] { return origin.closed.load(); }));
}

LAPILLI_TEST("a taken port stops the start") {
    asio::io_context io;
    tcp::acceptor taken(io, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0));
    FakeGuard guard;
    GatewayOptions options = gateway_options(config_to(1), guard);
    options.port = taken.local_endpoint().port();
    Gateway gateway(std::move(options));
    LAPILLI_CHECK(!error_of([&] { gateway.start(); }).empty());
}

LAPILLI_TEST("the request filter refuses one request and lets the next through") {
    int told = 0;
    bool disk_full = false;
    std::mutex mutex;
    std::vector<std::string> warnings;
    RequestFilterDeps deps;
    deps.record = [&disk_full](const Access&, int, const Decision&) {
        if (disk_full) throw std::runtime_error("disk full");
    };
    deps.notify = [&](const Access&, const std::string&) {
        std::lock_guard lock(mutex);
        ++told;
        throw std::runtime_error("offline");
    };
    deps.warn = [&](const std::string& message) {
        std::lock_guard lock(mutex);
        warnings.push_back(message);
    };
    deps.now_ms = [] { return 1000LL; };
    RequestFilter filter(parse_config(small_config()), std::move(deps));
    Access good = access_of(guard_fixture("detection").at(0).at("inspect"));
    Access bad = good;
    bad.country = "US";
    for (int i = 0; i < 30; ++i) LAPILLI_CHECK(!filter.inspect(bad));
    LAPILLI_CHECK(filter.inspect(good));
    LAPILLI_CHECK_EQ(filter.status().dump(), R"({"state":"armed","incident":null,"logging":"healthy"})");
    disk_full = true;
    filter.response(good, 200);
    LAPILLI_CHECK_EQ(text_of(filter.status(), "logging"), "failed");
    filter.stop();
    LAPILLI_CHECK_EQ(told, 1);
    LAPILLI_CHECK_EQ(warnings.size(), 2u);
    LAPILLI_CHECK(!filter.inspect(good));
}

LAPILLI_TEST("the site cutoff closes everything at the first suspicion and keeps trying") {
    Site site;
    site.contain_fails = true;
    site.notify_fails = true;
    SiteCutoff cutoff(parse_config(small_config()), site.deps());
    cutoff.start();
    Access good = access_of(guard_fixture("detection").at(0).at("inspect"));
    LAPILLI_CHECK(cutoff.inspect(good));
    Access bad = good;
    bad.path = "/.env";
    LAPILLI_CHECK(!cutoff.inspect(bad));
    LAPILLI_CHECK(!cutoff.inspect(good));
    LAPILLI_CHECK(cutoff.blocked());
    LAPILLI_CHECK_EQ(site.closed, 1);
    cutoff.trip("other", 5, "unclean_restart");
    LAPILLI_CHECK_EQ(text_of(cutoff.status()["incident"], "reason"), "exploit_path");
    LAPILLI_CHECK(soon([&] { return text_of(cutoff.status()["incident"], "containment") == "failed"; }));
    {
        std::lock_guard lock(site.mutex);
        site.contain_fails = false;
        site.notify_fails = false;
    }
    LAPILLI_CHECK(soon([&] {
        const Json incident = cutoff.status()["incident"];
        return text_of(incident, "containment") == "confirmed" && text_of(incident, "notifiedContainment") == "confirmed";
    }));
    cutoff.stop();
    LAPILLI_CHECK_EQ(site.saved.back().notification, "sent");
    LAPILLI_CHECK_EQ(site.told.back(), "confirmed");
}

LAPILLI_TEST("a cutoff that cannot be stored or recorded stays closed") {
    Site site;
    site.save_fails = true;
    SiteCutoff cutoff(parse_config(small_config()), site.deps());
    Access good = access_of(guard_fixture("detection").at(0).at("inspect"));
    LAPILLI_CHECK(cutoff.inspect(good));
    site.record_fails = true;
    cutoff.response(good, 200);
    LAPILLI_CHECK_EQ(text_of(cutoff.status()["incident"], "reason"), "evidence_failure");
    LAPILLI_CHECK(fields::is_true(cutoff.status()["incident"], "persistenceFailed"));

    Site later;
    later.stored = Incident::from_json(cutoff.status()["incident"]);
    SiteCutoff again(parse_config(small_config()), later.deps());
    LAPILLI_CHECK(again.blocked() && !again.inspect(good));
}

LAPILLI_TEST("the store keeps the incident, the clean end and the first state of a tunnel") {
    const test::TempDir folder;
    const std::string file = folder.str() + "/data/intrusion.sqlite";
    {
        IntrusionStore store(file);
        LAPILLI_CHECK(!store.read() && !store.was_running());
        store.mark_running(true);
        Incident incident = Incident::from_json(guard_fixture("messages")["incident"]);
        store.save(incident);
        incident.containment = "confirmed";
        store.save(incident);
        store.save_tunnel("t", Json{{"first", true}});
        store.save_tunnel("t", Json{{"first", false}});
    }
    IntrusionStore store(file);
    LAPILLI_CHECK(store.was_running());
    LAPILLI_CHECK_EQ(store.read()->containment, "confirmed");
    db::Database raw(file);
    LAPILLI_CHECK_EQ(raw.objects("SELECT payload FROM tunnel_snapshot").at(0).at("payload").get<std::string>(), R"({"first":true})");
    raw.exec("UPDATE incident SET payload='{}'");
    LAPILLI_CHECK(!error_of([&] { (void)store.read(); }).empty());
}
