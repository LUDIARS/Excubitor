// Domain: terminal-connections
// Stage 5i: the terminal page's connections, their credentials and what stands in front of them. The SSH side itself is compared with Node against
// a real server in native/tests/parity/pages-parity.mjs.
#include "backend/hub_routes.hpp"
#include "backend/review_routes.hpp"
#include "backend/terminal_routes.hpp"
#include "db/excubitor_schema.hpp"
#include "support/test_support.hpp"
#include "terminal/ssh.hpp"

#include <lapilli/test/check.hpp>

#include <functional>
#include <future>
#include <memory>

using namespace excubitor;
using namespace excubitor::terminal;

namespace {

const std::string kId = "0f0e0d0c-0b0a-4908-8706-050403020100";
const std::string kKey = "SHA256:" + std::string(43, 'A');

Json profile_json(const std::string& host = "192.168.1.5", const std::string& network = "private", const std::string& auth = "password") {
    return Json{{"id", kId}, {"serverName", " box "}, {"host", host}, {"port", 22}, {"network", network}, {"auth", auth}, {"hostKey", kKey}};
}

std::string code_of(const std::function<void()>& work) {
    try {
        work();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "";
}

std::shared_ptr<vault::SharedVault> made_up_vault(const std::string& folder) { return std::make_shared<vault::SharedVault>(folder, vault::DataKey::with_key(std::string(32, 'k'))); }

struct Page {
    test::TempDir folder;
    std::shared_ptr<vault::SharedVault> environment = made_up_vault(folder.str());
    std::shared_ptr<vault::SharedVault> credentials = made_up_vault(folder.file("terminal-credentials"));
    std::vector<std::string> addresses{"192.168.1.5"};
    backend::ApiRouter router{options()};

    Page() {
        backend::TerminalRoutesDeps deps;
        deps.vault_dir = folder.str();
        deps.environment = environment.get();
        deps.credentials = credentials;
        deps.resolver = [this](const std::string&) { return addresses; };
        deps.now_ms = [] { return 1000LL; };
        deps.new_id = [] { return std::string("id"); };
        deps.log = [](int, const std::string&, const Json&) {};
        backend::add_terminal_routes(router, std::move(deps));
    }
    static backend::ApiRouterOptions options() {
        backend::ApiRouterOptions out;
        out.log = [](int, const std::string&, const Json&) {};
        out.new_id = [] { return std::string("id"); };
        out.now_ms = [] { return 1000LL; };
        return out;
    }
    std::string ask(const std::string& method, const std::string& path, const Json& body = {}, const std::string& host = "127.0.0.1:17332", const std::string& mark = "1") {
        backend::LocalRequest request;
        request.method = method;
        request.target = request.path = "/api/v1/terminal/" + path;
        request.headers = {{"Host", host}, {"Content-Type", "application/json"}, {"x-excubitor-terminal", mark}};
        request.body = body.is_null() ? "" : body.dump();
        const auto answer = router.handle(request);
        return answer ? std::to_string(answer->status) + " " + answer->body : "none";
    }
};

} // namespace

LAPILLI_TEST("a profile is checked whole") {
    const auto profile = parse_profile(profile_json());
    LAPILLI_CHECK(profile.has_value() && profile->server_name == "box");
    for (const auto& [key, value] : std::vector<std::pair<std::string, Json>>{{"id", "x"}, {"serverName", "  "}, {"host", "-a"}, {"host", "a_b"}, {"host", ""}, {"port", 0}, {"port", 1.5}, {"network", "lan"}, {"hostKey", "SHA256:x"}, {"more", 1}}) {
        Json wrong = profile_json();
        wrong[key] = value;
        LAPILLI_CHECK(!parse_profile(wrong));
    }
    LAPILLI_CHECK(!parse_profile(profile_json("example.com", "external", "password")));
    LAPILLI_CHECK(parse_profile(profile_json("example.com", "external", "key")).has_value());
    LAPILLI_CHECK(parse_profile(profile_json("fd00::1")).has_value());
    const auto target = parse_target(Json{{"host", "Box.local"}, {"network", "private"}, {"auth", "key"}});
    LAPILLI_CHECK(target.has_value() && target->port == 22);
}

LAPILLI_TEST("a password only goes to the LAN or the VPN") {
    for (const char* address : {"10.0.0.1", "172.31.0.1", "192.168.0.1", "100.64.0.1", "fd00::1"}) LAPILLI_CHECK(is_private_address(address));
    for (const char* address : {"127.0.0.1", "169.254.0.1", "8.8.8.8", "::1", "fe80::1", "0.0.0.0", "10.0.0.0/8", "x"}) LAPILLI_CHECK(!is_private_address(address));
    const auto resolved = [](std::vector<std::string> addresses, const std::string& network, const std::string& auth) {
        return code_of([&] { throw std::runtime_error("at " + resolve_address({"box", 22, network, auth}, [&](const std::string&) { return addresses; })); });
    };
    LAPILLI_CHECK_EQ(resolved({"10.0.0.2", "10.0.0.1"}, "private", "password"), std::string("at 10.0.0.2"));
    LAPILLI_CHECK_EQ(resolved({"10.0.0.2", "8.8.8.8"}, "private", "key"), std::string("not_lan_or_vpn"));
    LAPILLI_CHECK_EQ(resolved({"8.8.8.8"}, "external", "key"), std::string("at 8.8.8.8"));
    LAPILLI_CHECK_EQ(resolved({"10.0.0.1"}, "external", "password"), std::string("external_requires_key"));
    LAPILLI_CHECK_EQ(resolved({}, "private", "key"), std::string("dns_failed"));
}

LAPILLI_TEST("a name that is not found in time is not waited for") {
    const auto asked = std::make_shared<std::promise<void>>();
    const auto may_answer = std::make_shared<std::promise<void>>();
    const Resolver slow = [asked, wait = may_answer->get_future().share()](const std::string&) {
        asked->set_value();
        wait.wait();
        return std::vector<std::string>{"10.0.0.1"};
    };
    LAPILLI_CHECK_EQ(code_of([&] { (void)resolve_address({"box", 22, "private", "key"}, [&](const std::string& host) { return within(std::chrono::milliseconds(20), slow, host); }); }), std::string("dns_failed"));
    asked->get_future().wait();
    may_answer->set_value();
    LAPILLI_CHECK_EQ(within(std::chrono::seconds(60), [](const std::string& host) { return std::vector<std::string>{host}; }, "a").front(), std::string("a"));
}

LAPILLI_TEST("the credentials stay in a Vault of their own") {
    Page page;
    const Json given{{"username", "me"}, {"password", "pw"}, {"passphrase", ""}};
    LAPILLI_CHECK_EQ(page.ask("PUT", "profiles/" + kId, Json{{"profile", profile_json()}, {"credentials", given}}), std::string("200 {\"ok\":true}"));
    const std::string listed = page.ask("GET", "profiles");
    LAPILLI_CHECK(listed.find("\"serverName\":\"box\"") != std::string::npos && listed.find("pw") == std::string::npos);
    const auto profile = *parse_profile(profile_json());
    LAPILLI_CHECK_EQ(*resolve_credentials(*page.credentials, profile).password, std::string("pw"));
    Json by_key = profile_json();
    by_key["auth"] = "key";
    LAPILLI_CHECK_EQ(code_of([&] { (void)resolve_credentials(*page.credentials, *parse_profile(by_key)); }), std::string("private_key_missing"));

    // What an older version kept: copied where nothing is yet, and left where it is.
    const std::string prefix = "TERMINAL_0F0E0D0C0B0A49088706050403020100_";
    page.environment->with([&](vault::Vault& vault) {
        vault.set_entry(prefix + "PASSWORD", "old", "secret", 1);
        vault.set_entry(prefix + "PRIVATE_KEY", "key", "secret", 1);
        return true;
    });
    LAPILLI_CHECK_EQ(page.ask("POST", "profiles/" + kId + "/import-vault"), std::string("200 {\"imported\":1,\"preserved\":1}"));
    LAPILLI_CHECK_EQ(*resolve_credentials(*page.credentials, *parse_profile(by_key)).private_key, std::string("key"));
    LAPILLI_CHECK_EQ(*resolve_credentials(*page.credentials, profile).password, std::string("pw"));

    LAPILLI_CHECK_EQ(page.ask("DELETE", "profiles/" + kId), std::string("200 {\"ok\":true}"));
    LAPILLI_CHECK_EQ(page.ask("DELETE", "profiles/" + kId), std::string("404 {\"error\":\"profile_not_found\"}"));
    LAPILLI_CHECK_EQ(code_of([&] { (void)resolve_credentials(*page.credentials, profile); }), std::string("username_missing"));
    LAPILLI_CHECK_EQ(page.environment->with([&](vault::Vault& vault) { return vault.values_of({prefix + "PASSWORD"}).size(); }), std::size_t{1});
}

LAPILLI_TEST("only a page of this machine gets to the terminal") {
    Page page;
    const std::string refused = "403 {\"error\":\"local_terminal_only\"}";
    LAPILLI_CHECK_EQ(page.ask("GET", "profiles", {}, "127.0.0.1:17332", ""), refused);
    LAPILLI_CHECK(page.ask("GET", "profiles", {}, "ex.example.com").starts_with("403 "));
    backend::LocalRequest request;
    request.headers = {{"Host", "localhost:17332"}, {"Origin", "http://localhost:5173"}};
    LAPILLI_CHECK(!backend::is_local_terminal_request(request));
    request.headers[1].second = "http://localhost:17332";
    LAPILLI_CHECK(backend::is_local_terminal_request(request));
    LAPILLI_CHECK_EQ(page.ask("POST", "inspect", Json{{"host", "x"}}), std::string("400 {\"error\":\"invalid_target\"}"));
    page.addresses = {"8.8.8.8"};
    LAPILLI_CHECK_EQ(page.ask("PUT", "profiles/" + kId, Json{{"profile", profile_json("box")}}), std::string("400 {\"error\":\"not_lan_or_vpn\"}"));
    page.folder.write("terminal-connections.json", "{}");
    LAPILLI_CHECK_EQ(page.ask("GET", "profiles"), std::string("400 {\"error\":\"terminal_operation_failed\"}"));
}

LAPILLI_TEST("a server that is not there or says nothing is told by its code") {
    LAPILLI_CHECK_EQ(code_of([] { (void)read_host_key("127.0.0.1", 1); }), std::string("host_key_probe_failed"));
    const auto profile = *parse_profile(profile_json());
    Credentials given;
    given.username = "me";
    given.password = "pw";
    Profile nowhere = profile;
    nowhere.target.port = 1;
    LAPILLI_CHECK_EQ(code_of([&] { (void)run_command("127.0.0.1", nowhere, given, "x", std::chrono::seconds(5), {}); }), std::string("ssh_connection_failed"));
    LAPILLI_CHECK_EQ(code_of([&] { (void)run_command("127.0.0.1", nowhere, given, "x", std::chrono::seconds(5), [] { return false; }); }), std::string("aborted"));
}

LAPILLI_TEST("the reviews of the checkouts are listed and read") {
    const test::TempDir folder;
    folder.write("Alpha/review/latest.json", R"({"date":"2026-01-02","critical_count":2,"weighted_score":"B"})");
    folder.write("Alpha/review/2026-01-02/REVIEW.md", "# 二");
    folder.write("Alpha/review/2025-12-31/REVIEW.md", "old");
    folder.write("Alpha/review/notes/x.md", "x");
    folder.write("beta/review/latest.json", "broken");
    folder.write("Gamma/src/x", "");
    backend::ApiRouter router(Page::options());
    backend::add_review_routes(router, folder.str());
    const auto ask = [&router](const std::string& path) {
        backend::LocalRequest request;
        request.method = "GET";
        request.target = request.path = "/api/v1/reviews" + path;
        request.headers = {{"Host", "127.0.0.1:17332"}};
        const auto answer = router.handle(request);
        return std::to_string(answer->status) + " " + answer->body;
    };
    const Json all = lapilli::json::parse(ask("").substr(4));
    LAPILLI_CHECK_EQ(all["items"].dump(), std::string(R"([{"repo":"Alpha","latest_date":"2026-01-02","weighted_score":"B","critical_count":2,"high_count":0,"fix_pr":null},)"
                                                       R"({"repo":"beta","latest_date":null,"weighted_score":null,"critical_count":0,"high_count":0,"fix_pr":null}])"));
    LAPILLI_CHECK(ask("/Alpha").find(R"("dates":["2026-01-02","2025-12-31"])") != std::string::npos);
    LAPILLI_CHECK_EQ(ask("/Alpha/2026-01-02/REVIEW.md"), std::string("200 # 二"));
    LAPILLI_CHECK_EQ(ask("/.."), std::string(R"(400 {"error":"invalid_repo"})"));
    for (const char* path : {"/Alpha/2026-01-02/latest.json", "/Alpha/..%2f/REVIEW.md"}) LAPILLI_CHECK_EQ(ask(path), std::string(R"(400 {"error":"invalid_path"})"));
    LAPILLI_CHECK(ask("/Alpha/2026-01-03/REVIEW.md").starts_with("404 "));
}
