// Topology and the child environment: sources, priority and variable order.
#include "process/inject.hpp"
#include "process/service_version.hpp"
#include "process/topology.hpp"
#include "secrets/service_agent_token.hpp"
#include "support/test_support.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/test/check.hpp>

using namespace excubitor;
using excubitor::test::FakeEnv;
using excubitor::test::TempDir;
using Json = lapilli::Json;

namespace {

Json expected() { return lapilli::json::parse(test::fixture("crypto/expected.json")); }

std::string names_of(const Json& env) {
    std::string out;
    for (const auto& [name, unused] : env.items()) {
        (void)unused;
        out += name + ",";
    }
    return out;
}

struct Fixture {
    TempDir dir;
    FakeEnv env;
    std::unique_ptr<secrets::MasterKeys> keys;
    std::unique_ptr<secrets::ConfigStore> config;
    std::unique_ptr<vault::Vault> vault;
    std::vector<std::string> warnings;
    process::InjectContext context;

    Fixture() {
        dir.write("vault/vault.json", test::fixture("crypto/vault.json"));
        dir.write("app/package.json", R"({"name":"app","version":" 1.2.3 "})");
        env.set("EXCUBITOR_CONFIG_PATH", dir.file("absent/config.enc"));
        env.set("EXCUBITOR_MASTER_KEY", expected()["master_secret"].get<std::string>());
        keys = std::make_unique<secrets::MasterKeys>(env);
        config = std::make_unique<secrets::ConfigStore>(env, *keys);
        vault = std::make_unique<vault::Vault>(
            dir.file("vault"), vault::DataKey::with_key(*lapilli::crypto::from_hex(expected()["dek_hex"].get<std::string>())));
        context.env = &env;
        context.cwd = dir.file("Excubitor");
        context.ars_root = dir.str();
        context.global_env = {{"GLOBAL", "g"}, {"SHARED", "global"}};
        context.topology = {{"DEMO_PORT", "4000"}, {"SHARED", "topology"}, {"API_TOKEN", "topology"}};
        context.config = config.get();
        context.master_keys = keys.get();
        context.vault = vault.get();
        context.warnings = &warnings;
    }
};

} // namespace

LAPILLI_TEST("env_key and EXCUBITOR_TOPOLOGY_HOSTS") {
    LAPILLI_CHECK_EQ(process::env_key("cernere-backend-dev"), std::string("CERNERE_BACKEND_DEV"));
    LAPILLI_CHECK_EQ(process::env_key("a.b_c9"), std::string("A_B_C9"));
    const auto hosts = process::parse_topology_hosts(" cernere=100.84.227.24 , ,x = y.local");
    LAPILLI_CHECK_EQ(hosts.at("cernere"), std::string("100.84.227.24"));
    LAPILLI_CHECK_EQ(hosts.at("x"), std::string("y.local"));
    for (const char* bad : {"a", "a=b=c", "=b", "a=bad host"}) {
        LAPILLI_CHECK_THROWS_AS(process::parse_topology_hosts(bad), std::invalid_argument);
    }
}

LAPILLI_TEST("topology: derived URL / PORT, provides on top, host override") {
    const Json catalog = lapilli::json::parse(
        R"({"services":[{"code":"cernere","port":3000,"provides":{"CERNERE_URL":"http://${host}:${port}/api","CERNERE_WS":"ws://${host}:${port}"}},)"
        R"({"code":"no-port","provides":{"P":"xy"}},{"code":"web-app","port":5173}]})");
    const Json env = process::build_topology_env(catalog, {{"cernere", "10.0.0.5"}});
    LAPILLI_CHECK_EQ(lapilli::json::stringify(env),
                     std::string(R"({"CERNERE_PORT":"3000","CERNERE_URL":"http://10.0.0.5:3000/api","WEB_APP_PORT":"5173",)"
                                 R"("WEB_APP_URL":"http://localhost:5173","CERNERE_WS":"ws://10.0.0.5:3000","P":"xy"})"));
    auto invalid = catalog;
    invalid["services"][1]["provides"]["P"] = "x${port}y";
    LAPILLI_CHECK_THROWS_AS(process::build_topology_env(invalid, {}), std::invalid_argument);
    FakeEnv bad({{"EXCUBITOR_TOPOLOGY_HOSTS", "broken"}});
    std::vector<std::string> warnings;
    const Json fallback = process::topology_from_catalog(catalog, bad, warnings);
    LAPILLI_CHECK_EQ(fallback["CERNERE_URL"].get<std::string>(), std::string("http://localhost:3000/api"));
    LAPILLI_CHECK_EQ(warnings.size(), std::size_t(1));
}

LAPILLI_TEST("resolve_inject_env: priority, order, Vault, token and version") {
    Fixture f;
    const Json service = {
        {"code", "demo"},
        {"cwd", f.dir.file("app")},
        {"log_path", "D:/LUDIARS/logs/demo"},
        {"env", {{"STATIC", "s"}, {"SHARED", "static"}, {"LUDIARS_ROOT", "overridden"}}},
    };
    const Json env = process::resolve_inject_env(service, f.context);
    LAPILLI_CHECK_EQ(names_of(env), std::string("LUDIARS_ROOT,VESTIGIUM_LOGS_DIR,GLOBAL,SHARED,DEMO_PORT,API_TOKEN,STATIC,"
                                                "MULTI_LINE,UNICODE_VALUE,EXCUBITOR_AGENT_TOKEN,EXCUBITOR_SERVICE_VERSION,"
                                                "VITE_EXCUBITOR_SERVICE_VERSION,"));
    LAPILLI_CHECK_EQ(env["LUDIARS_ROOT"].get<std::string>(), std::string("overridden"));
    LAPILLI_CHECK_EQ(env["VESTIGIUM_LOGS_DIR"].get<std::string>(), std::string("D:/LUDIARS/logs"));
    LAPILLI_CHECK_EQ(env["SHARED"].get<std::string>(), std::string("static"));
    LAPILLI_CHECK_EQ(env["API_TOKEN"].get<std::string>(), std::string("tok-123"));
    LAPILLI_CHECK_EQ(env["UNICODE_VALUE"].get<std::string>(), expected()["vault_values"]["UNICODE_VALUE"].get<std::string>());
    LAPILLI_CHECK_EQ(env["EXCUBITOR_AGENT_TOKEN"].get<std::string>(),
                     expected()["service_agent_tokens"]["demo"].get<std::string>());
    LAPILLI_CHECK_EQ(env["EXCUBITOR_SERVICE_VERSION"].get<std::string>(), std::string("1.2.3"));
    LAPILLI_CHECK_EQ(env["VITE_EXCUBITOR_SERVICE_VERSION"].get<std::string>(), std::string("1.2.3"));
}

LAPILLI_TEST("resolve_inject_env refuses what Node refuses") {
    Fixture f;
    const Json missing = {{"code", "other"}};
    LAPILLI_CHECK_THROWS_AS(process::resolve_inject_env(missing, f.context), std::runtime_error);

    const Json legacy = {{"code", "plain"}, {"infisical", {{"project_id", "p"}, {"environment", "dev"}, {"inject", true}}}};
    bool threw = false;
    try {
        process::resolve_inject_env(legacy, f.context);
    } catch (const std::runtime_error& error) {
        threw = true;
        LAPILLI_CHECK_EQ(std::string(error.what()),
                         std::string("service plain requires Vault bindings before legacy inject can be retired"));
    }
    LAPILLI_CHECK(threw);

    const Json requires_secret = {{"code", "plain"}, {"requires_secret", Json::array({{{"service", "x"}, {"keys", {"A", "B"}}}})}};
    threw = false;
    try {
        process::resolve_inject_env(requires_secret, f.context);
    } catch (const std::runtime_error& error) {
        threw = true;
        LAPILLI_CHECK_EQ(std::string(error.what()), std::string("service plain missing required Vault bindings or values: A, B"));
    }
    LAPILLI_CHECK(threw);
}

LAPILLI_TEST("Excubitor's own services get no secret-agent token; unversioned services say so") {
    Fixture f;
    for (const Json& service : {Json{{"code", "excubitor-remote-mcp"}}, Json{{"code", "x"}, {"project_code", "Ex"}}}) {
        const Json env = process::resolve_inject_env(service, f.context);
        LAPILLI_CHECK(!env.contains("EXCUBITOR_AGENT_TOKEN"));
        LAPILLI_CHECK_EQ(env["EXCUBITOR_SERVICE_VERSION"].get<std::string>(), std::string("0.0.0+unversioned"));
    }
}

LAPILLI_TEST("service version falls back to the git hash") {
    TempDir dir;
    dir.write("repo/.git/HEAD", "ref: refs/heads/main\n");
    dir.write("repo/.git/packed-refs", "# pack-refs\n0123456789abcdef0123456789abcdef01234567 refs/heads/main\n");
    dir.write("repo/sub/file", "");
    LAPILLI_CHECK_EQ(process::service_runtime_version({{"code", "a"}, {"cwd", dir.file("repo/sub")}}),
                     std::string("0.0.0+0123456789ab"));
    dir.write("repo/.git/refs/heads/main", "fedcba9876543210fedcba9876543210fedcba98\n");
    LAPILLI_CHECK_EQ(process::service_runtime_version({{"code", "a"}, {"exec", dir.file("repo/sub/app.exe")}}),
                     std::string("0.0.0+fedcba987654"));
    dir.write("wt/.git", "gitdir: ../repo/.git/worktrees/wt\n");
    dir.write("repo/.git/worktrees/wt/HEAD", "abcdefabcdefabcdefabcdefabcdefabcdefabcd\n");
    dir.write("repo/.git/worktrees/wt/commondir", "../..\n");
    LAPILLI_CHECK_EQ(process::service_runtime_version({{"code", "a"}, {"cwd", dir.file("wt")}}),
                     std::string("0.0.0+abcdefabcdef"));
    LAPILLI_CHECK(!process::normalized_version_component(Json("1.0\n2")).has_value());
    LAPILLI_CHECK(!process::normalized_version_component(Json(3)).has_value());
}

LAPILLI_TEST("Cc values replace only required keys, blanks fall back, static and reserved values never qualify") {
    Fixture f;
    Json service={{"code","demo"},{"required_env",{"API_TOKEN","UNICODE_VALUE"}},
                  {"env",{{"RELAY_TOKEN","ignored"}}}};
    Json runtime={{"API_TOKEN","one-shot"},{"UNICODE_VALUE"," "}};
    f.context.runtime_env=&runtime;
    auto env=process::resolve_inject_env(service,f.context);
    LAPILLI_CHECK(env.at("API_TOKEN")=="one-shot" && !env.contains("RELAY_TOKEN"));
    LAPILLI_CHECK(env.at("UNICODE_VALUE")==expected()["vault_values"]["UNICODE_VALUE"]);
    runtime["UNKNOWN"]="private";
    LAPILLI_CHECK_THROWS_AS(process::resolve_inject_env(service,f.context),std::runtime_error);
    f.context.runtime_env=nullptr;
    service["required_env"]={"GLOBAL","RELAY_TOKEN"};
    try {
        process::resolve_inject_env(service,f.context);
        LAPILLI_CHECK(false);
    } catch (const std::runtime_error& e) {
        LAPILLI_CHECK_EQ(std::string(e.what()),std::string("service demo missing required env: GLOBAL, RELAY_TOKEN"));
    }
}

LAPILLI_TEST("runtimeEnv cannot change owner, access, route or display policy even for declared names") {
    Fixture f;
    for (auto name:{"CONCORDIA_OWNER_DISCORD_IDS","CONCORDIA_ACCESS_ROLE","PUBLIC_URL","DISPLAY_LABEL","CONCORDIA_MODE"}) {
        Json service={{"code",std::string_view(name)=="CONCORDIA_MODE"?"concordia":"demo"},{"required_env",Json::array({name})}};
        Json runtime={{name,"synthetic"}};
        f.context.runtime_env=&runtime;
        try {
            process::resolve_inject_env(service,f.context);
            LAPILLI_CHECK(false);
        } catch (const std::runtime_error& error) {
            LAPILLI_CHECK_EQ(std::string(error.what()),std::string("runtime injection denied"));
        }
    }
}
