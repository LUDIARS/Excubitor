// Domain: secrets
// Stage 5f: config.enc written from C++ (src/secrets/notifications.test.ts, runtime-config*.test.ts,
// cf-tunnel-config.test.ts, master-key.test.ts), the agent tokens and the settings routes.
#include "backend/config_routes.hpp"
#include "secrets/agent_token.hpp"
#include "secrets/config_paths.hpp"
#include "secrets/encrypted_blob.hpp"
#include "secrets/key_store.hpp"
#include "secrets/service_agent_token.hpp"
#include "secrets/settings.hpp"
#include "support/test_support.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/test/check.hpp>

#include <thread>

using namespace excubitor;
using lapilli::Json;
namespace be = excubitor::backend;

namespace {

constexpr const char* kWebhook = "https://discord.com/api/webhooks/123/first-value";
constexpr const char* kOtherWebhook = "https://discord.com/api/webhooks/456/second-value";

struct Fixture {
    test::TempDir dir;
    test::FakeEnv env;
    std::vector<std::string> logs;
    std::unique_ptr<secrets::Settings> settings;
    std::vector<std::string> sent;
    std::vector<std::string> reloads;
    bool reload_fails = false;
    be::ApiRouter router{be::ApiRouterOptions{{}, {}, [](int, const std::string&, const Json&) {}, [] { return std::string("id"); }, [] { return 0LL; }}};

    Fixture() {
        env.set("EXCUBITOR_CONFIG_PATH", dir.file("config/config.enc"));
        env.set("EXCUBITOR_MASTER_KEY_DIR", dir.file("keys"));
        open();
        be::add_config_routes(router, {settings.get(), [this](const std::string& reason) {
                                           reloads.push_back(reason);
                                           if (reload_fails) throw std::runtime_error("catalog.yaml cannot be read");
                                       },
                                       [this](const std::string& url, const std::string& content) {
                                           if (url == kOtherWebhook) throw std::runtime_error("Discord webhook failed: HTTP 404");
                                           sent.push_back(url + " " + content);
                                       }});
    }
    /** A process that starts anew. */
    void open() {
        settings = std::make_unique<secrets::Settings>(env, [this](int, const std::string& message, const Json& fields) {
            logs.push_back(message + " " + lapilli::json::stringify(fields));
        });
    }
    std::string file() const { return lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(dir.file("config/config.enc")), 1 << 20); }
    std::pair<int, Json> call(const std::string& method, const std::string& path, const Json& body = Json::object()) {
        be::LocalRequest request;
        request.method = method;
        request.target = request.path = path;
        request.headers = {{"Host", "127.0.0.1:17332"}, {"Content-Type", "application/json"}};
        request.body = lapilli::json::stringify(body);
        const auto response = router.handle(request);
        if (!response) return {0, nullptr};
        return {response->status, lapilli::json::parse(response->body)};
    }
};

std::string failure(const std::function<void()>& work) {
    try {
        work();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "";
}

secrets::DiscordInput discord(const char* url, bool enabled = true) {
    secrets::DiscordInput input;
    if (url != nullptr) input.webhook_url = url;
    input.enabled = enabled;
    return input;
}

} // namespace

LAPILLI_TEST("a missing master key is made once and only for this user") {
    test::TempDir dir;
    test::FakeEnv env({{"EXCUBITOR_MASTER_KEY_DIR", dir.file("new/keys")}});
    secrets::ensure_master_key(env);
    const std::string key = secrets::MasterKeys(env).current();
    secrets::ensure_master_key(env);
    LAPILLI_CHECK_EQ(secrets::MasterKeys(env).current(), key);
    LAPILLI_CHECK_EQ(lapilli::crypto::base64_decode(key)->size(), std::size_t{32});
#ifndef _WIN32
    const auto mode = std::filesystem::status(dir.file("new/keys/master.key")).permissions();
    LAPILLI_CHECK((mode & std::filesystem::perms::mask) == (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write));
#endif
    test::FakeEnv given({{"EXCUBITOR_MASTER_KEY_DIR", dir.file("unused")}, {"EXCUBITOR_MASTER_KEY", "given"}});
    secrets::ensure_master_key(given);
    LAPILLI_CHECK(!std::filesystem::exists(dir.file("unused")));
}

LAPILLI_TEST("two that make the key at the same time end up with one") {
    test::TempDir dir;
    const auto location = secrets::key_location(dir.str(), "master.key");
    std::vector<std::string> keys(8);
    std::vector<std::thread> threads;
    for (auto& key : keys) threads.emplace_back([&key, &location] { key = secrets::load_or_create_key(location); });
    for (auto& thread : threads) thread.join();
    for (const auto& key : keys) LAPILLI_CHECK_EQ(key, keys[0]);
    LAPILLI_CHECK_EQ(keys[0].size(), std::size_t{32});
}

LAPILLI_TEST("the settings survive a restart, encrypted") {
    Fixture test;
    test.settings->set_domain_root(" Example.test ");
    test.settings->save_discord(discord(kWebhook));
    LAPILLI_CHECK(test.file().find("example") == std::string::npos);
    LAPILLI_CHECK(test.file().find("first-value") == std::string::npos);
    LAPILLI_CHECK(secrets::is_encrypted_blob(lapilli::json::parse(test.file())));
    test.open();
    LAPILLI_CHECK_EQ(test.settings->domain_root_status()["value"], Json(".example.test"));
    LAPILLI_CHECK_EQ(test.settings->domain_root_status()["source"], Json("config"));
    LAPILLI_CHECK_EQ(*test.settings->discord_webhook(), std::string(kWebhook));
    for (const auto& line : test.logs) LAPILLI_CHECK(line.find("first-value") == std::string::npos);
}

LAPILLI_TEST("a file that another process wrote is read again") {
    Fixture test;
    test.settings->set_domain_root("one.test");
    secrets::Settings other(test.env, [](int, const std::string&, const Json&) {});
    (void)test.settings->read();
    other.save_cf_tunnel(std::vector<std::string>{"app.one.test"});
    test.settings->set_domain_root("longer-name.test");
    test.open();
    LAPILLI_CHECK_EQ(test.settings->cf_tunnel_status()["allowed_hostnames"], Json::array({"app.one.test"}));
    LAPILLI_CHECK_EQ(test.settings->domain_root_status()["value"], Json(".longer-name.test"));
}

LAPILLI_TEST("without the master key config.enc is not replaced; a file of another key is kept beside the new one") {
    Fixture test;
    test.settings->set_domain_root("one.test");
    const std::string before = test.file();
    const auto location = secrets::key_location(test.dir.file("keys"), "master.key");
    const std::string right = lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(location.path), 4096);
    lapilli::fs::write_file(lapilli::fs::from_utf8(location.path), "not a key");
    test.open();
    LAPILLI_CHECK_EQ(test.settings->domain_root_status()["source"], Json("unset"));
    LAPILLI_CHECK_EQ(failure([&] { test.settings->set_domain_root("two.test"); }), std::string("config.enc is not writable: the master key could not be loaded"));
    LAPILLI_CHECK_EQ(test.file(), before);
    lapilli::fs::write_file(lapilli::fs::from_utf8(location.path), right);
    LAPILLI_CHECK_EQ(test.settings->domain_root_status()["value"], Json(".one.test"));

    test.env.set("EXCUBITOR_MASTER_KEY", "another key");
    test.open();
    test.settings->set_domain_root("two.test");
    LAPILLI_CHECK(test.file() != before);
    LAPILLI_CHECK_EQ(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(test.dir.file("config/config.enc.unreadable")), 1 << 20), before);
}

LAPILLI_TEST("a file of the old guessable key is written again with the stored one") {
    Fixture test;
    secrets::ensure_master_key(test.env);
    const std::string old = secrets::MasterKeys(test.env).legacy().at(0);
    test.dir.write("config/config.enc", lapilli::json::stringify(secrets::seal_encrypted_blob(lapilli::json::parse(R"({"settings":{"domainRoot":".old.test"}})"), old)));
    test.settings->migrate_legacy();
    LAPILLI_CHECK(!secrets::open_encrypted_blob(lapilli::json::parse(test.file()), old));
    LAPILLI_CHECK(secrets::open_encrypted_blob(lapilli::json::parse(test.file()), secrets::MasterKeys(test.env).current()).has_value());
    LAPILLI_CHECK_EQ(test.settings->domain_root_status()["value"], Json(".old.test"));
}

LAPILLI_TEST("Discord settings: kept, cleared and refused") {
    Fixture test;
    LAPILLI_CHECK_EQ(failure([&] { test.settings->save_discord(discord(nullptr)); }), std::string("Discord webhook URL is required when notifications are enabled"));
    LAPILLI_CHECK_EQ(failure([&] { test.settings->save_discord(discord("https://example.test/x")); }), std::string("Discord webhook host is not allowed"));
    auto input = discord(kWebhook);
    input.peer_alerts = true;
    input.downtime_threshold_sec = 120;
    // Named first: MSVC cannot turn a raw string next to a backslash into the text of a failed check.
    const std::string saved = R"({"configured":true,"enabled":true,"source":"config","downtime_threshold_sec":120,"notify_recovery":true,"peer_alerts":true,"storePath":")" +
                              test.dir.file("config/config.enc") + "\"}";
    LAPILLI_CHECK_EQ(lapilli::json::stringify(test.settings->save_discord(input)), saved);
    LAPILLI_CHECK_EQ(test.settings->save_discord(discord(nullptr))["peer_alerts"], Json(true));
    LAPILLI_CHECK_EQ(*test.settings->discord_webhook(), std::string(kWebhook));
    auto clear = discord(nullptr, false);
    clear.clear_webhook = true;
    LAPILLI_CHECK_EQ(test.settings->save_discord(clear)["configured"], Json(false));
    test.env.set("EXCUBITOR_DISCORD_WEBHOOK_URL", kOtherWebhook);
    LAPILLI_CHECK_EQ(test.settings->discord_status()["source"], Json("env"));
}

LAPILLI_TEST("package audit and Ergo watch keep webhooks of their own") {
    Fixture test;
    test.settings->save_package_audit({std::string(kWebhook), true, false});
    test.settings->save_ergo_watch({{std::string(kWebhook), true, false}, std::string(kOtherWebhook), false});
    LAPILLI_CHECK(!test.settings->discord_webhook().has_value());
    LAPILLI_CHECK_EQ(*test.settings->package_audit_webhook(), std::string(kWebhook));
    LAPILLI_CHECK_EQ(test.settings->ergo_watch_status()["private_configured"], Json(true));
    const Json after = test.settings->save_ergo_watch({{std::nullopt, true, false}, std::nullopt, true});
    LAPILLI_CHECK_EQ(after["private_configured"], Json(false));
    LAPILLI_CHECK_EQ(after["configured"], Json(true));
    test.settings->save_package_audit({std::nullopt, false, false});
    LAPILLI_CHECK(!test.settings->package_audit_webhook().has_value());
}

LAPILLI_TEST("cf-tunnel host names are normalized") {
    Fixture test;
    const Json status = test.settings->save_cf_tunnel(std::vector<std::string>{" App.Example.test ", "app.example.test", "", "*.dev.example.test"});
    LAPILLI_CHECK_EQ(status["allowed_hostnames"], Json::array({"app.example.test", "*.dev.example.test"}));
    LAPILLI_CHECK_EQ(test.settings->save_cf_tunnel(std::nullopt)["allowed_hostnames"].size(), std::size_t{2});
    LAPILLI_CHECK(failure([&] { test.settings->save_cf_tunnel(std::vector<std::string>{"https://a.test"}); }).find("\"https://a.test\"") != std::string::npos);
    test.env.set("EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES", "x.test, Y.test");
    LAPILLI_CHECK_EQ(test.settings->cf_tunnel_status()["allowed_hostnames"], Json::array({"x.test", "y.test"}));
    LAPILLI_CHECK_EQ(test.settings->cf_tunnel_status()["stored"]["allowed_hostnames"].size(), std::size_t{2});
    LAPILLI_CHECK_EQ(test.settings->save_cf_tunnel(std::vector<std::string>{})["stored"]["allowed_hostnames"], Json::array());
}

LAPILLI_TEST("elements of a runtime config list are changed by match") {
    const Json config = lapilli::json::parse(R"({"clients":[{"id":"a","secret":"s1"},{"id":"b","secret":"s2","off":null},"text"],"other":1})");
    const auto apply = [&config](const Json& match, const std::optional<Json>& set, bool remove) {
        return secrets::update_runtime_config_elements(config, "clients", match, set, remove);
    };
    const auto set = apply(Json{{"id", "a"}}, Json{{"secret", "new"}}, false);
    LAPILLI_CHECK_EQ(set.second, 1);
    LAPILLI_CHECK_EQ(set.first["clients"][0]["secret"], Json("new"));
    LAPILLI_CHECK_EQ(set.first["other"], Json(1));
    LAPILLI_CHECK_EQ(apply(Json{{"off", nullptr}}, std::nullopt, true).first["clients"], Json::array({"text"}));
    LAPILLI_CHECK_EQ(apply(Json{{"id", "none"}}, std::nullopt, true).second, 0);
    LAPILLI_CHECK_EQ(failure([&] { apply(Json::object(), std::nullopt, true); }), std::string("match must name at least one field"));
    LAPILLI_CHECK_EQ(failure([&] { apply(Json{{"id", "a"}}, std::nullopt, false); }), std::string("specify exactly one of set or remove"));
    LAPILLI_CHECK_EQ(failure([&] { apply(Json{{"id", "a"}}, Json::object(), false); }), std::string("set must name at least one field"));
}

LAPILLI_TEST("routes: a runtime config never comes back") {
    Fixture test;
    const std::string path = "/api/v1/config/services/demo/runtime-config";
    LAPILLI_CHECK_EQ(lapilli::json::stringify(test.call("PUT", path, lapilli::json::parse(R"({"config":{"b":1,"a":[{"id":"x","v":"hidden"}]}})")).second),
                     std::string(R"({"ok":true,"code":"demo","runtime_config":{"configured":true,"keys":["a","b"]}})"));
    const auto patched = test.call("PATCH", path + "/elements", lapilli::json::parse(R"({"key":"a","match":{"id":"x"},"set":{"v":"other"}})"));
    LAPILLI_CHECK_EQ(lapilli::json::stringify(patched.second),
                     std::string(R"({"ok":true,"code":"demo","matched":1,"runtime_config":{"configured":true,"keys":["a","b"]}})"));
    LAPILLI_CHECK_EQ((*test.settings->runtime_config("demo"))["a"][0]["v"], Json("other"));
    LAPILLI_CHECK_EQ(test.call("GET", "/api/v1/config/services/Demo/runtime-config").first, 400);
    LAPILLI_CHECK_EQ(test.call("PATCH", path + "/elements", Json{{"key", "a"}, {"match", Json::object()}, {"more", 1}}).second["detail"]["formErrors"],
                     Json::array({"Unrecognized key(s) in object: 'more'"}));
    LAPILLI_CHECK_EQ(test.call("PUT", path, Json{{"config", nullptr}}).second["runtime_config"]["configured"], Json(false));
    for (const auto& line : test.logs) LAPILLI_CHECK(line.find("hidden") == std::string::npos);
}

LAPILLI_TEST("routes: the domain root reloads the catalog and the webhook tests answer") {
    Fixture test;
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/config/domain-root", Json{{"domain_root", "site.test"}}).second["domain_root"]["value"], Json(".site.test"));
    LAPILLI_CHECK_EQ(test.reloads.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/config/domain-root", Json{{"domain_root", "no spaces"}}).second["error"], Json("invalid_domain_root"));
    LAPILLI_CHECK_EQ(test.call("POST", "/api/v1/config/notifications/discord/test").first, 400);
    LAPILLI_CHECK_EQ(test.call("PUT", "/api/v1/config/notifications/discord", Json{{"webhook_url", kWebhook}, {"enabled", true}}).first, 200);
    LAPILLI_CHECK_EQ(test.call("POST", "/api/v1/config/notifications/discord/test").first, 200);
    LAPILLI_CHECK_EQ(test.sent.size(), std::size_t{1});
    test.call("PUT", "/api/v1/config/notifications/package-audit/discord", Json{{"webhook_url", kOtherWebhook}, {"enabled", true}});
    LAPILLI_CHECK_EQ(test.call("POST", "/api/v1/config/notifications/package-audit/discord/test").first, 502);
}

LAPILLI_TEST("routes: a setting that is fine and cannot be kept is not told as a wrong one") {
    Fixture test;
    // The catalog cannot be read again: the setting is kept, and that is said beside it.
    test.reload_fails = true;
    const auto kept = test.call("PUT", "/api/v1/config/domain-root", Json{{"domain_root", "site.test"}});
    LAPILLI_CHECK_EQ(kept.first, 200);
    LAPILLI_CHECK_EQ(kept.second["ok"], Json(true));
    LAPILLI_CHECK_EQ(kept.second["warning"], Json("catalog_reload_failed"));
    LAPILLI_CHECK_EQ(kept.second["message"], Json("catalog.yaml cannot be read"));
    LAPILLI_CHECK_EQ(test.settings->domain_root_status()["value"], Json(".site.test"));
    test.reload_fails = false;
    LAPILLI_CHECK(!test.call("PUT", "/api/v1/config/domain-root", Json{{"domain_root", "site.test"}}).second.contains("warning"));

    // A directory in the place of the file: nothing can be written there.
    test::TempDir other;
    test.env.set("EXCUBITOR_CONFIG_PATH", other.file(""));
    test.open();
    be::ApiRouter router{be::ApiRouterOptions{{}, {}, [](int, const std::string&, const Json&) {}, [] { return std::string("id"); }, [] { return 0LL; }}};
    be::add_config_routes(router, {test.settings.get(), [](const std::string&) {}, [](const std::string&, const std::string&) {}});
    be::LocalRequest request;
    request.method = "PUT";
    request.target = request.path = "/api/v1/config/notifications/discord";
    request.headers = {{"Host", "127.0.0.1:17332"}, {"Content-Type", "application/json"}};
    request.body = lapilli::json::stringify(Json{{"webhook_url", kWebhook}, {"enabled", true}});
    const auto broken = router.handle(request);
    LAPILLI_CHECK_EQ(broken->status, 500);
    LAPILLI_CHECK_EQ(lapilli::json::parse(broken->body)["error"], Json("config_save_failed"));
}

LAPILLI_TEST("routes: a runtime config has a limit, and what was there stays") {
    Fixture test;
    const std::string path = "/api/v1/config/services/demo/runtime-config";
    LAPILLI_CHECK_EQ(test.call("PUT", path, Json{{"config", Json{{"list", Json::array({Json{{"id", "a"}}})}}}}).first, 200);
    const std::string large(std::size_t{1} << 20, 'x');
    const auto refused = test.call("PUT", path, Json{{"config", Json{{"text", large}}}});
    LAPILLI_CHECK_EQ(refused.first, 400);
    LAPILLI_CHECK_EQ(refused.second["error"], Json("invalid_runtime_config"));
    LAPILLI_CHECK_EQ(test.call("PATCH", path + "/elements", Json{{"key", "list"}, {"match", Json{{"id", "a"}}}, {"set", Json{{"text", large}}}}).first, 400);
    LAPILLI_CHECK_EQ((*test.settings->runtime_config("demo"))["list"][0], Json({{"id", "a"}}));
}

LAPILLI_TEST("agent tokens: made once, and a service's own names its service") {
    test::TempDir dir;
    const auto quiet = [](int, const std::string&, const Json&) {};
    test::FakeEnv env({{"EXCUBITOR_AGENT_TOKEN_PATH", dir.file("agent/secret-agent.token")}});
    const std::string token = secrets::load_or_create_agent_token(env, quiet);
    LAPILLI_CHECK_EQ(token.size(), std::size_t{64});
    LAPILLI_CHECK_EQ(secrets::load_or_create_agent_token(env, quiet), token);
    const std::string own = secrets::service_agent_token("demo", "master");
    env.set("EXCUBITOR_AGENT_TOKEN", own);
    LAPILLI_CHECK_EQ(secrets::load_or_create_agent_token(env, quiet), token);
    env.set("EXCUBITOR_AGENT_TOKEN", "given");
    LAPILLI_CHECK_EQ(secrets::load_or_create_agent_token(env, quiet), std::string("given"));

    LAPILLI_CHECK_EQ(*secrets::verify_service_agent_token(own, "master"), std::string("demo"));
    LAPILLI_CHECK(!secrets::verify_service_agent_token(own, "other"));
    LAPILLI_CHECK(!secrets::verify_service_agent_token(own + "x", "master"));
    LAPILLI_CHECK(!secrets::verify_service_agent_token("exsa1.other" + own.substr(10), "master"));
    for (const char* wrong : {"", "exsa1.", "exsa1..x", "exsa1.demo", "demo"}) LAPILLI_CHECK(!secrets::verify_service_agent_token(wrong, "master"));
}
