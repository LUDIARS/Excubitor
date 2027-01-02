// Domain: http-api
// The features' part of the backend: its version (backend/build_version), its routes and the built page through the
// real server and a request body limit per path.
#include "lapilli/test/check.hpp"

#include "backend/build_version.hpp"
#include "backend/full_backend.hpp"
#include "backend/http_relay.hpp"
#include "db/excubitor_schema.hpp"
#include "db/sqlite.hpp"
#include "secrets/settings_entrance.hpp"
#include "support/test_support.hpp"

#include <lapilli/json.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>

#include <filesystem>
#include <future>
#include <string>
#include <vector>

namespace be = excubitor::backend;
namespace asio = boost::asio;
using excubitor::test::FakeEnv;
using lapilli::Json;

namespace {

/** A git that answers the two commands the version needs. */
be::GitRunner fake_git(std::optional<std::string> count, std::optional<std::string> hash, int* calls = nullptr) {
    return [=](const std::vector<std::string>& args, const std::string&) -> std::optional<std::string> {
        if (calls != nullptr) ++*calls;
        return args.at(0) == "rev-list" ? count : hash;
    };
}

const Json kCatalog = {{"services", Json::array()}, {"project_versions", {{"excubitor", {{"major", 1}, {"minor", 4}}}}}};

std::string send_raw(std::uint16_t port, const std::string& raw) {
    asio::io_context io;
    asio::ip::tcp::socket socket(io);
    socket.connect({asio::ip::make_address_v4("127.0.0.1"), port});
    asio::write(socket, asio::buffer(raw));
    std::string out;
    char buffer[4096];
    boost::system::error_code ec;
    while (!ec) out.append(buffer, socket.read_some(asio::buffer(buffer), ec));
    return out;
}

std::string get(std::uint16_t port, const std::string& target) {
    return send_raw(port, "GET " + target + " HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

} // namespace

LAPILLI_TEST("build version: catalog major.minor with the commit count, the env build number first, 0 without git") {
    const Json git = be::resolve_build_version(kCatalog, "excubitor", "/x", FakeEnv(), fake_git("812", "0123456789ab"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(git),
                     std::string(R"({"project_code":"excubitor","major":1,"minor":4,"patch":812,"version":"1.4.812",)"
                                 R"("patch_source":"git","git_hash":"0123456789ab"})"));
    LAPILLI_CHECK_EQ(be::runtime_version_of(git), std::string("1.4.812"));

    int calls = 0;
    const Json by_env = be::resolve_build_version(
        kCatalog, "excubitor", "/x", FakeEnv({{"EXCUBITOR_BUILD_NUMBER", "-1"}, {"BUILD_NUMBER", " 77 "}}), fake_git("812", "h", &calls));
    LAPILLI_CHECK_EQ(by_env["version"], Json("1.4.77"));
    LAPILLI_CHECK_EQ(by_env["patch_source"], Json("env"));
    LAPILLI_CHECK_EQ(calls, 1);  // only the hash

    const Json fallback = be::resolve_build_version(kCatalog, "excubitor", "/x", FakeEnv(), fake_git(std::nullopt, std::nullopt));
    LAPILLI_CHECK_EQ(fallback["version"], Json("1.4.0"));
    LAPILLI_CHECK_EQ(fallback["patch_source"], Json("fallback"));
    LAPILLI_CHECK(fallback["git_hash"].is_null());
}

LAPILLI_TEST("build version: null for a project the catalog does not name, published as 0.0.0+unversioned") {
    LAPILLI_CHECK(be::resolve_build_version(Json::object(), "excubitor", "/x", FakeEnv(), fake_git("1", "h")).is_null());
    LAPILLI_CHECK(be::resolve_build_version(kCatalog, "other", "/x", FakeEnv(), fake_git("1", "h")).is_null());
    LAPILLI_CHECK_EQ(be::runtime_version_of(nullptr), std::string("0.0.0+unversioned"));
}

LAPILLI_TEST("full backend: routes and the built page answer what the scoped handlers leave, nothing else") {
    excubitor::test::TempDir dir;
    dir.write("frontend/dist/index.html", "<html>app</html>");
    dir.write("frontend/dist/assets/app.js", "run()");
    dir.write("outside.txt", "outside");
    const FakeEnv env({{"EXCUBITOR_BUILD_NUMBER", "5"}});
    std::promise<std::string> published;
    be::BootInfo boot;
    boot.service = true;
    boot.version = "unknown";
    be::FullBackendOptions features;
    features.root = dir.str();
    features.db_path = dir.file("excubitor.sqlite");
    features.boot = boot;
    features.env = &env;
    features.log = [](const std::string&, int, const std::string&, const Json&) {};
    features.on_version = [&published](const std::string& version) { published.set_value(version); };
    {
        excubitor::db::Database database(features.db_path, true);
        excubitor::db::ensure_excubitor_schema(database);
    }
    be::FullBackend full(std::move(features));
    full.use_catalog(kCatalog);
    full.start();
    be::RelayOptions options;
    options.local = [](const be::LocalRequest& request) -> std::optional<be::LocalResponse> {
        if (request.path != "/health" && request.path != "/" && request.path != "/api/v1/system") return std::nullopt;
        return be::LocalResponse{200, "application/json", "{}"};
    };
    options.routes_take = [&full](const std::string& method, const std::string& path) { return full.takes(method, path); };
    options.routes = [&full](const be::HttpRequest& request) { return full.answer(request); };
    be::RelayServer server(options);
    const auto port = server.listen();
    server.start();

    LAPILLI_CHECK_EQ(published.get_future().get(), std::string("1.4.5"));
    const std::string system = get(port, "/api/v1/system");
    LAPILLI_CHECK(system.starts_with("HTTP/1.1 200"));
    LAPILLI_CHECK(has(system, R"("service_mode":true)") && has(system, R"("runtime_version":"1.4.5")"));
    LAPILLI_CHECK(has(system, "x-excubitor-request-id: "));
    LAPILLI_CHECK(send_raw(port, "GET /api/v1/system HTTP/1.1\r\nHost: attacker.invalid\r\nConnection: close\r\n\r\n").starts_with("HTTP/1.1 403"));

    // The boundary of the scoped handlers holds for the routes too.
    for (const char* header : {"X-Forwarded-For: 100.64.0.10", "Cf-Connecting-Ip: 100.64.0.10", "Origin: https://attacker.invalid"}) {
        for (const char* target : {"/api/v1/system", "/"}) {
            LAPILLI_CHECK(send_raw(port, std::string("GET ") + target + " HTTP/1.1\r\nHost: localhost\r\n" + header + "\r\nConnection: close\r\n\r\n")
                              .starts_with("HTTP/1.1 403"));
        }
    }

    const std::string page = get(port, "/");
    LAPILLI_CHECK(page.starts_with("HTTP/1.1 200") && page.ends_with("<html>app</html>"));
    LAPILLI_CHECK(has(page, "Cache-Control: no-cache"));
    // The page runs scripts, so the policy of the plain pages must not reach it.
    LAPILLI_CHECK(has(page, "Content-Security-Policy: object-src 'none'; base-uri 'self'") && !has(page, "default-src"));
    LAPILLI_CHECK(has(get(port, "/assets/app.js?v=1"), "text/javascript"));
    for (const char* target : {"/assets", "/none.js", "/../outside.txt", "/%2e%2e/outside.txt", "/..%5coutside.txt", "/api/v1/none"}) {
        LAPILLI_CHECK(get(port, target).starts_with("HTTP/1.1 501"));
    }
    LAPILLI_CHECK(send_raw(port, "POST /assets/app.js HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\nConnection: close\r\n\r\n").starts_with("HTTP/1.1 501"));
    LAPILLI_CHECK(get(port, "/health").ends_with("{}"));
    server.stop();
    full.stop();
}

LAPILLI_TEST("full backend: a safe boot shows the services and controls none; one place writes the settings") {
    for (const std::string site : {"safe", "pages", "signed-in"}) {
        const bool control = site != "safe";
        excubitor::test::TempDir dir;
        const FakeEnv env({{"HOME", dir.str()},
                           {"APPDATA", dir.str()},
                           {"EXCUBITOR_BUILD_NUMBER", "5"},
                           {"EXCUBITOR_CONFIG_PATH", dir.file("config.enc")},
                           {"EXCUBITOR_VAULT_DIR", dir.file("vault")}});
        be::FullBackendOptions features;
        features.root = dir.str();
        features.db_path = dir.file("excubitor.sqlite");
        features.env = &env;
        features.log = [](const std::string&, int, const std::string&, const Json&) {};
        features.control = control;
        features.edits_settings = site != "signed-in";
        {
            excubitor::db::Database database(features.db_path, true);
            excubitor::db::ensure_excubitor_schema(database);
        }
        be::FullBackend full(std::move(features));
        Json catalog = kCatalog;
        catalog["services"].push_back(Json{{"code", "demo"}, {"name", "Demo"}, {"runtime", "native"}, {"exec", "/nowhere"}});
        full.use_catalog(catalog);
        const auto call = [&full](const std::string& method, const std::string& path, const std::string& body = "") {
            be::HttpRequest request;
            request.method = method;
            request.target = request.path = path;
            request.headers = {{"host", "localhost"}, {"content-type", "application/json"}};
            request.body = body;
            return full.answer(request).value_or(be::LocalResponse{501, "", ""});
        };
        LAPILLI_CHECK(has(call("GET", "/api/v1/projects").body, R"("code":"demo")"));
        LAPILLI_CHECK_EQ(call("GET", "/api/chains/c-1/1").status != 501, control);
        LAPILLI_CHECK_EQ(std::filesystem::exists(dir.file("chains.lock")), control);
        if (!control) {
            const auto refused = call("POST", "/api/v1/services/demo/control", R"({"action":"start"})");
            LAPILLI_CHECK(refused.status == 502 && !has(refused.body, "\"ok\":true") && has(refused.body, "service control is off"));
            LAPILLI_CHECK_EQ(call("POST", "/api/v1/excubitor/control", R"({"action":"restart"})").status, 503);
        }
        const int pages = site == "pages" ? 200 : 501;
        LAPILLI_CHECK_EQ(call("PUT", "/api/v1/vault/entries/A", R"({"value":"x"})").status, pages);
        LAPILLI_CHECK_EQ(call("GET", "/api/v1/config").status, pages);
        LAPILLI_CHECK_EQ(call("POST", "/api/v1/secrets/resolve", "{}").status, pages == 200 ? 401 : 501);
        LAPILLI_CHECK_EQ(std::filesystem::exists(dir.file("vault/vault.json")), pages == 200);
        full.stop();
    }
}

LAPILLI_TEST("the Vault and the settings have one entrance at a site, and none without a sign-in where one can be asked for") {
    using excubitor::secrets::SettingsEntrance;
    const auto entrance = [](bool signed_in_built, const std::optional<std::string>& setting) {
        FakeEnv env;
        if (setting) env.set("EXCUBITOR_SETTINGS", *setting);
        return excubitor::secrets::settings_entrance(env, signed_in_built);
    };
    LAPILLI_CHECK(entrance(true, "1") == SettingsEntrance::signed_in);
    LAPILLI_CHECK(entrance(false, std::nullopt) == SettingsEntrance::pages);
    LAPILLI_CHECK(entrance(false, "0") == SettingsEntrance::pages);
    LAPILLI_CHECK(entrance(false, "1") == SettingsEntrance::none);
    for (const std::optional<std::string>& other : {std::optional<std::string>(), std::optional<std::string>(""), std::optional<std::string>("0"), std::optional<std::string>("true")}) {
        LAPILLI_CHECK(entrance(true, other) == SettingsEntrance::none);
    }
}

LAPILLI_TEST("server: a path's own body limit, never above the server's; the whole request reaches the routes") {
    be::RelayOptions options;
    options.body_bytes = 8;
    options.body_limit = [](const std::string& path) -> std::size_t { return path == "/small" ? 2 : 100; };
    options.routes = [](const be::HttpRequest& request) -> std::optional<be::LocalResponse> {
        be::LocalResponse response;
        response.body = request.method + "|" + request.path + "|" + request.query + "|" + request.body + "|" + request.remote_address + "|" +
                        request.header("X-Two").value_or("-") + "|" + (request.connected() ? "here" : "gone");
        return response;
    };
    be::RelayServer server(options);
    const auto port = server.listen();
    server.start();
    const auto post = [port](const std::string& target, const std::string& body) {
        return send_raw(port, "POST " + target + " HTTP/1.1\r\nHost: localhost\r\nx-two: 2\r\nConnection: close\r\nContent-Length: " +
                                  std::to_string(body.size()) + "\r\n\r\n" + body);
    };
    LAPILLI_CHECK(post("/a?b=c", "12345678").ends_with("POST|/a|b=c|12345678|127.0.0.1|2|here"));
    LAPILLI_CHECK(post("/a", "123456789").starts_with("HTTP/1.1 413"));
    LAPILLI_CHECK(post("/small", "12").starts_with("HTTP/1.1 200"));
    LAPILLI_CHECK(post("/small", "123").starts_with("HTTP/1.1 413"));
}
