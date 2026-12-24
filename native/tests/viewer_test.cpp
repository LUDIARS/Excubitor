// Domain: viewer
// Stage 5i: the combined viewer. native/tests/fixtures/viewer.json holds what the Node version made of made-up catalogs, pages and headers;
// the worker answers over a real socket, in front of a small service of the test.
#include "common/json_fields.hpp"
#include "common/reverse_proxy.hpp"
#include "support/test_support.hpp"
#include "viewer/headers.hpp"
#include "viewer/rewrite.hpp"
#include "viewer/worker.hpp"

#include <lapilli/test/check.hpp>
#include <lapilli/text.hpp>

#include <boost/asio/buffer.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>

#include <algorithm>
#include <atomic>
#include <mutex>
#include <thread>

using namespace excubitor;
using namespace excubitor::viewer;
namespace asio = boost::asio;
using asio::ip::tcp;

namespace {

const Json& cases(const char* part) {
    static const Json kAll = lapilli::json::parse(test::fixture("viewer.json"));
    return kAll.at(part);
}

/** Without regard to the order of keys. */
std::string same(const Json& value) { return nlohmann::json::parse(value.dump()).dump(); }

Json catalog() { return Json{{"services", cases("services")}}; }

std::map<std::string, bool> prefs() { return cases("prefs").get<std::map<std::string, bool>>(); }

Target target_of(const std::string& code) { return *viewer_target(catalog(), prefs(), code); }

Json written(const Target& target) {
    Json origins = Json::object();
    for (const auto& [origin, prefix] : target.origins) origins[origin] = prefix;
    return Json{{"code", target.code}, {"prefix", target.prefix}, {"upstream", target.upstream.href()}, {"origins", std::move(origins)}};
}

HttpHead head_of(const Json& fields) {
    HeaderFields raw;
    if (fields.is_object()) {
        for (const auto& [name, value] : fields.items()) raw.emplace_back(name, value.get<std::string>());
    } else {
        for (const Json& field : fields) raw.emplace_back(field[0].get<std::string>(), field[1].get<std::string>());
    }
    return HttpHead(raw);
}

/** "name: value", sorted. */
Json lines_of(const HttpHead& head) {
    std::vector<std::string> lines;
    for (const auto& [name, value] : head.fields()) lines.push_back(name + ": " + value);
    std::sort(lines.begin(), lines.end());
    return lines;
}

/** Answers every request with what it is given, and keeps what it was asked. */
struct Service {
    asio::io_context io;
    tcp::acceptor acceptor{io, tcp::endpoint(asio::ip::make_address("127.0.0.1"), 0)};
    std::string answer;
    std::mutex mutex;
    std::string asked;
    std::atomic<bool> done{false};
    std::thread thread;

    explicit Service(std::string bytes) : answer(std::move(bytes)), thread([this] { serve(); }) {}
    ~Service() {
        done = true;
        boost::system::error_code ec;
        tcp::socket(io).connect(acceptor.local_endpoint(), ec);
        thread.join();
    }
    int port() { return acceptor.local_endpoint().port(); }
    std::string request() {
        std::lock_guard lock(mutex);
        return asked;
    }
    void serve() {
        while (true) {
            tcp::socket socket(io);
            boost::system::error_code ec;
            acceptor.accept(socket, ec);
            if (done) return;
            std::string text;
            char bytes[4096];
            while (!ec && text.find("\r\n\r\n") == std::string::npos) text.append(bytes, socket.read_some(asio::buffer(bytes), ec));
            {
                std::lock_guard lock(mutex);
                asked = text;
            }
            asio::write(socket, asio::buffer(answer), ec);
        }
    }
};

/** One request; everything that comes back until the connection ends. */
std::string ask(int port, const std::string& request) {
    asio::io_context io;
    tcp::socket socket(io);
    socket.connect(tcp::endpoint(asio::ip::make_address("127.0.0.1"), static_cast<asio::ip::port_type>(port)));
    asio::write(socket, asio::buffer(request));
    std::string out;
    boost::system::error_code ec;
    char bytes[4096];
    while (!ec) out.append(bytes, socket.read_some(asio::buffer(bytes), ec));
    return out;
}

std::string get(const std::string& path, const std::string& more = "") { return "GET " + path + " HTTP/1.1\r\nHost: view.example\r\nConnection: close\r\n" + more + "\r\n"; }

bool begins(const std::string& answer, int status) { return answer.starts_with("HTTP/1.1 " + std::to_string(status) + " "); }
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

/** A viewer folder with a list that shows one service. */
struct Folder {
    test::TempDir folder;
    long long now = 1000;

    explicit Folder(int service_port) {
        Json services = Json::array();
        services.push_back(Json{{"code", "shop"}, {"name", "Shop"}, {"port", service_port}, {"component", "web"}, {"viewer", Json{{"enabled", true}}}});
        publish_manifest(folder.file("viewer-manifest.json"), Json{{"services", std::move(services)}}, {}, lapilli::json::parse(R"({"projects":[]})"), now);
        folder.write("page/index.html", "<p>all</p>");
        folder.write("page/assets/a.js", "1");
        folder.write("secret.txt", "secret");
    }
    WorkerOptions options() {
        WorkerOptions out;
        out.manifest_file = folder.file("viewer-manifest.json");
        out.page_folder = folder.file("page");
        out.now_ms = [this] { return now; };
        return out;
    }
};

} // namespace

LAPILLI_TEST("the same services are shown, and at the same place") {
    Json entries = Json::array();
    for (const Entry& entry : viewer_entries(catalog(), prefs())) {
        entries.push_back(Json{{"code", entry.code}, {"name", entry.name}, {"href", entry.href}, {"excludedReason", fields::or_null(entry.excluded)}});
    }
    LAPILLI_CHECK_EQ(entries.dump(), cases("entries").dump());
    const Json& targets = cases("targets");
    for (const auto& [code, wanted] : targets.items()) {
        const auto target = viewer_target(catalog(), prefs(), code);
        LAPILLI_CHECK_EQ(code + same(target ? written(*target) : Json()), code + same(wanted));
    }
}

LAPILLI_TEST("references lead back to the viewer, and requests to the service alone") {
    const Target shop = target_of("shop");
    for (const Json& row : cases("references")) LAPILLI_CHECK_EQ(viewer_url(row[0].get<std::string>(), shop), row[1].get<std::string>());
    for (const Json& row : cases("requests")) {
        const std::string path = row[1].get<std::string>();
        LAPILLI_CHECK_EQ(path + Json(fields::or_null(upstream_path(path, target_of(row[0].get<std::string>())))).dump(), path + row[2].dump());
    }
}

LAPILLI_TEST("styles, modules and pages come out as Node writes them") {
    const Target shop = target_of("shop");
    for (const Json& row : cases("styles")) LAPILLI_CHECK_EQ(rewrite_css(row[0].get<std::string>(), shop), row[1].get<std::string>());
    for (const Json& row : cases("modules")) LAPILLI_CHECK_EQ(rewrite_modules(row[0].get<std::string>(), shop), row[1].get<std::string>());
    for (const Json& row : cases("html")) {
        HttpHead head = head_of(row["policy"]);
        LAPILLI_CHECK_EQ(rewrite_html(row["page"].get<std::string>(), shop, head, "NONCE"), row["text"].get<std::string>());
        LAPILLI_CHECK_EQ(lines_of(head).dump(), lines_of(head_of(row["headers"])).dump());
    }
}

LAPILLI_TEST("a module that is met twice is changed once") {
    // Without a semicolon Node finds the same name again and writes the prefix into it twice.
    LAPILLI_CHECK_EQ(rewrite_modules("export const a = 1\nimport b from \"/b.js\"\n", target_of("shop")), std::string("export const a = 1\nimport b from \"/viewer/apps/shop/b.js\"\n"));
}

LAPILLI_TEST("each side gets the headers it may have") {
    const Target shop = target_of("shop");
    for (const Json& row : cases("incoming")) {
        HttpHead sent = upstream_head(head_of(row["fields"]), shop, row["cookies"].get<bool>());
        LAPILLI_CHECK_EQ(*sent.find("host"), std::string("127.0.0.1:9000"));
        sent.erase("host");
        LAPILLI_CHECK_EQ(lines_of(sent).dump(), row["sent"].dump());
    }
    for (const Json& row : cases("answers")) {
        HttpHead given = head_of(row["fields"]);
        to_viewer_head(given, shop);
        LAPILLI_CHECK_EQ(lines_of(given).dump(), row["given"].dump());
    }
    for (const Json& row : cases("crossing")) LAPILLI_CHECK_EQ(row["fields"].dump() + (is_cross_app(head_of(row["fields"]), shop) ? "true" : "false"), row["fields"].dump() + row["cross"].dump());
}

LAPILLI_TEST("a list is taken whole or not at all") {
    for (const Json& row : cases("manifests")) {
        const std::string text = row["document"].dump();
        Json read;
        try {
            const Manifest manifest = parse_manifest(text, 1000);
            read = row["document"];
            Json entries = Json::array();
            for (const Entry& entry : manifest.entries) entries.push_back(Json{{"code", entry.code}, {"name", entry.name}, {"href", entry.href}, {"excludedReason", nullptr}});
            Json targets = Json::array();
            for (const Target& target : manifest.targets) targets.push_back(written(target));
            read["entries"] = std::move(entries);
            read["targets"] = std::move(targets);
            if (!manifest.monitor.is_null()) read["monitor"] = manifest.monitor;
        } catch (const std::exception&) {
            read = nullptr;
        }
        LAPILLI_CHECK_EQ(text + same(read), text + same(row["read"]));
    }
}

LAPILLI_TEST("what the management process writes is what the worker reads") {
    const test::TempDir folder;
    const std::string file = folder.file("data/viewer-manifest.json");
    Json component = cases("manifests")[1]["document"]["monitor"]["projects"][0]["components"][0];
    const Json shown = monitor_snapshot(Json::array({Json{{"project_code", "P"}, {"project_name", "P"}, {"components", Json::array({component})}, {"log_path", "x"}}}));
    LAPILLI_CHECK(!has(shown.dump(), "SECRET") && !has(shown.dump(), "log_path"));
    publish_manifest(file, catalog(), prefs(), shown, 1000);
    const Manifest manifest = read_manifest(file, 30999);
    LAPILLI_CHECK(manifest.target("shop") != nullptr && manifest.target("closed") == nullptr);
    LAPILLI_CHECK_EQ(manifest.entries.back().code, std::string("excubitor"));
    const Json listed = service_entries(manifest);
    LAPILLI_CHECK_EQ(listed[0]["status"].get<std::string>(), std::string("unknown"));
    bool expired = false;
    try {
        (void)read_manifest(file, 31000);
    } catch (const std::exception&) {
        expired = true;
    }
    LAPILLI_CHECK(expired);
    component.erase("state");
    bool refused = false;
    try {
        (void)monitor_snapshot(Json::array({Json{{"project_code", "P"}, {"project_name", "P"}, {"components", Json::array({component})}}}));
    } catch (const std::exception&) {
        refused = true;
    }
    LAPILLI_CHECK(refused);
}

LAPILLI_TEST("the worker shows its page, the listed services and nothing else") {
    Service service("HTTP/1.1 200 OK\r\nContent-Type: text/html\r\nSet-Cookie: sid=1; Path=/\r\nTransfer-Encoding: chunked\r\n\r\n1a\r\n<head></head><a href=\"/x\">\r\n0\r\n\r\n");
    Folder folder(service.port());
    Worker worker(folder.options());
    worker.start();
    const auto status = [&worker](const std::string& path, int wanted, const std::string& more = "") {
        const std::string answer = ask(worker.port(), get(path, more));
        LAPILLI_CHECK_EQ(path + " " + answer.substr(9, 3), path + " " + std::to_string(wanted));
        return answer;
    };
    LAPILLI_CHECK(has(status("/health", 200), "viewer-dmz"));
    LAPILLI_CHECK(has(status("/?a=1", 308), "location: /viewer/?a=1"));
    LAPILLI_CHECK(has(status("/viewer/", 200), "<p>all</p>"));
    LAPILLI_CHECK(has(status("/assets/a.js", 200), "text/javascript"));
    LAPILLI_CHECK(has(status("/api/v1/viewer/services", 200), "\"shop\""));
    LAPILLI_CHECK(has(status("/viewer/apps/shop?x", 308), "location: /viewer/apps/shop/?x"));
    for (const char* path : {"/api/v1/services", "/mcp", "/index.html", "/assets/../secret.txt", "/assets/%2e%2e/%2e%2e/secret.txt", "/assets/..%2f..%2fsecret.txt", "/viewer/apps/other/"}) status(path, 404);
    status("/viewer/apps/shop/a%2fb", 400);
    status("/viewer/apps/shop/sw.js", 403, "Service-Worker: script\r\n");

    const std::string page = status("/viewer/apps/shop/a?b=1", 200, "Cookie: exv_shop.c2lk=9; other=1\r\nX-Forwarded-For: 1.1.1.1\r\n");
    LAPILLI_CHECK(has(page, "<a href=\"/viewer/apps/shop/x\">") && has(page, "/viewer/runtime.js"));
    LAPILLI_CHECK(has(page, "set-cookie: exv_shop.c2lk=1; Path=/viewer/apps/shop/;") && !has(page, "transfer-encoding"));
    const std::string asked = lapilli::text::ascii_lower(service.request());
    LAPILLI_CHECK(asked.starts_with("get /a?b=1 http/1.1\r\n") && has(asked, "cookie: sid=9\r\n") && !has(asked, "x-forwarded-for") && has(asked, "x-forwarded-prefix: /viewer/apps/shop\r\n"));

    // From another service's page: read without cookies, change nothing.
    const std::string from_other = "Sec-Fetch-Site: same-origin\r\nSec-Fetch-Mode: cors\r\nReferer: https://view.example/viewer/apps/other/\r\n";
    status("/viewer/apps/shop/a", 200, "Cookie: exv_shop.c2lk=9\r\n" + from_other);
    LAPILLI_CHECK(!has(lapilli::text::ascii_lower(service.request()), "cookie:"));
    LAPILLI_CHECK(begins(ask(worker.port(), "POST /viewer/apps/shop/a HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\nConnection: close\r\n" + from_other + "\r\n"), 403));

    // The list has run out: nothing is shown any more.
    folder.now += 30'000;
    status("/health", 503);
    status("/viewer/apps/shop/a", 503);
    LAPILLI_CHECK(begins(ask(worker.port(), get("/viewer/apps/shop/ws", "Upgrade: websocket\r\n").replace(get("/viewer/apps/shop/ws").find("close"), 5, "Upgrade")), 503));
    worker.stop();
}

LAPILLI_TEST("a body keeps its frame when the client asks to drop the header") {
    Service service("HTTP/1.1 204 No Content\r\n\r\n");
    Folder folder(service.port());
    Worker worker(folder.options());
    worker.start();
    const std::string answer = ask(worker.port(), "POST /viewer/apps/shop/a HTTP/1.1\r\nHost: x\r\nConnection: close, content-length\r\nContent-Length: 27\r\n\r\nGET /smuggled HTTP/1.1\r\nA: b");
    LAPILLI_CHECK(begins(answer, 204));
    LAPILLI_CHECK(has(lapilli::text::ascii_lower(service.request()), "content-length: 27\r\n"));
    worker.stop();
}

LAPILLI_TEST("a WebSocket goes through, and one to nowhere is refused") {
    Service service("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: k\r\nX-More: 1\r\n\r\nhello");
    Folder folder(service.port());
    Worker worker(folder.options());
    worker.start();
    const std::string rest = " HTTP/1.1\r\nHost: x\r\nConnection: Upgrade\r\nUpgrade: websocket\r\nSec-WebSocket-Key: k\r\n\r\n";
    const std::string answer = ask(worker.port(), "GET /viewer/apps/shop/ws?q" + rest);
    LAPILLI_CHECK(begins(answer, 101) && has(answer, "sec-websocket-accept: k") && !has(answer, "x-more") && answer.ends_with("\r\n\r\nhello"));
    LAPILLI_CHECK(service.request().starts_with("GET /ws?q HTTP/1.1\r\n"));
    LAPILLI_CHECK(begins(ask(worker.port(), "GET /viewer/apps/other/ws" + rest), 404));
    LAPILLI_CHECK(begins(ask(worker.port(), "GET /health" + rest), 404));
    worker.stop();
}

LAPILLI_TEST("what is thrown while a connection is served is told, and the next one is served") {
    std::mutex mutex;
    std::vector<std::string> told;
    ReverseProxy proxy({.port = 0,
                        .name = "test proxy",
                        .decide = [](ProxyRequest request) -> ProxyDecision {
                            if (request.target == "/broken") throw std::runtime_error("no answer to this");
                            if (request.target == "/odd") throw 7;
                            return bare_answer(204);
                        },
                        .on_failure = [&](const std::string& message) {
                            std::lock_guard lock(mutex);
                            told.push_back(message);
                        }});
    proxy.start();
    LAPILLI_CHECK_EQ(ask(proxy.port(), get("/broken")), std::string());
    LAPILLI_CHECK_EQ(ask(proxy.port(), get("/odd")), std::string());
    LAPILLI_CHECK(begins(ask(proxy.port(), get("/")), 204));
    proxy.stop();
    std::lock_guard lock(mutex);
    LAPILLI_CHECK_EQ(told.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(told.at(0), std::string("test proxy: serving a connection failed: no answer to this"));
    LAPILLI_CHECK_EQ(told.at(1), std::string("test proxy: serving a connection failed: unknown error"));
}
