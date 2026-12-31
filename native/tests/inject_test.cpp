// Domain: env-management-and-injection
// Topology and the child environment: sources, priority and variable order.
#include "process/inject.hpp"
#include "process/public_env.hpp"
#include "process/startup_env.hpp"
#include "process/service_version.hpp"
#include "process/topology.hpp"
#include "secrets/cipher.hpp"
#include "secrets/service_agent_token.hpp"
#include "support/test_support.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/test/check.hpp>

using namespace excubitor;
using excubitor::test::FakeEnv;
using excubitor::test::TempDir;
using Json = lapilli::Json;

namespace {

using State = process::PublicValue::State;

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

LAPILLI_TEST("Cc values replace only required keys, blanks fall back, undeclared and reserved values never qualify") {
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
    // API_TOKEN comes from the topology too, but its name keeps it with the Vault.
    service["code"]="plain";
    service["required_env"]={"GLOBAL","ABSENT","API_TOKEN","RELAY_TOKEN"};
    try {
        process::resolve_inject_env(service,f.context);
        LAPILLI_CHECK(false);
    } catch (const std::runtime_error& e) {
        LAPILLI_CHECK_EQ(std::string(e.what()),std::string("service plain missing required env: ABSENT, API_TOKEN, RELAY_TOKEN"));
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

LAPILLI_TEST("public setting names: addresses, time limits and plain places, never what may hold a credential") {
    for (const char* name : {"SAMPLE_HOST", "SAMPLE_API_PORT", "SAMPLE_ENV", "SAMPLE_PUBLIC_URL", "SAMPLE_FRONTEND_URL", "SAMPLE_API_URL",
                             "SAMPLE_DATA_DIR", "SAMPLE_REVIEW_ROOT", "SAMPLE_CHILD_FILE", "SAMPLE_JOB_TIMEOUT_MS"}) {
        LAPILLI_CHECK(process::is_public_setting_name(name));
    }
    for (const char* name :
         {"DATABASE_URL", "SAMPLE_DATABASE_URL", "REDIS_URL", "SAMPLE_REDIS_URL", "SAMPLE_WEBHOOK_URL", "SAMPLE_DSN_URL", "JWT_SECRET", "SAMPLE_PRIVATE_KEY",
          "SAMPLE_SECRET_KEY", "SAMPLE_SERVICE_LINK_KEY", "SAMPLE_SESSION_KEY", "SAMPLE_RECOVERY_CODE_KEY", "WEBAUTHN_RP_ID",
          "WEBAUTHN_ORIGINS", "SAMPLE_TOKEN", "SAMPLE_API_KEY", "SAMPLE_PASSWORD", "SAMPLE_TOKEN_HOST", "SAMPLE_SECRET_PORT",
          "SAMPLE_KEY_ENV", "SAMPLE_PASSWORD_HOST", "SAMPLE_WEBHOOK_PUBLIC_URL", "SAMPLE_SESSION_HOST", "SAMPLE_CREDENTIAL_HOST",
          "RELAY_TOKEN", "SAMPLE_OWNER_IDS", "CONCORDIA_ACCESS_ROLE", "CONCORDIA_MODE", "EXCUBITOR_HOST", "NODE_SAMPLE_ENV",
          "LD_SAMPLE_HOST", "_HOST", "sample_host", "SAMPLE_HOSTS", "SAMPLE HOST",
          // Only these whole endings: any folder or file could be where a key is kept.
          "SAMPLE_DIR", "SAMPLE_CONFIG_DIR", "SAMPLE_ROOT", "SAMPLE_FILE", "SAMPLE_ENV_FILE", "SAMPLE_TLS_FILE", "SAMPLE_PATH",
          "SAMPLE_TOKEN_FILE", "SAMPLE_TOKEN_MODE", "SAMPLE_PROJECT_KEY", "SAMPLE_KEY_DATA_DIR", "SAMPLE_SECRET_REVIEW_ROOT",
          "SAMPLE_TOKEN_CHILD_FILE", "SAMPLE_VAULT_DATA_DIR", "SAMPLE_CERT_DATA_DIR", "SAMPLE_AUTH_CHILD_FILE", "SAMPLE_SSH_DATA_DIR",
          "SAMPLE_TOKEN_TIMEOUT_MS", "SAMPLE_MS", "EXCUBITOR_DATA_DIR", "_DATA_DIR"}) {
        LAPILLI_CHECK(!process::is_public_setting_name(name));
    }
}

LAPILLI_TEST("public_value: a catalog value must have the form the name promises") {
    const auto value_of = [](const std::string& name, const Json& value) -> std::optional<std::string> {
        const auto found = process::public_value({{"code", "x"}, {"env", {{name, value}}}}, Json::object(), name);
        LAPILLI_CHECK(found.state == State::usable || found.value.empty());
        return found.state == State::usable ? std::optional<std::string>(found.value) : std::nullopt;
    };
    for (const char* host : {"127.0.0.1", "[::1]", "0.0.0.0", "web.example.test"}) LAPILLI_CHECK(value_of("SAMPLE_HOST", host) == host);
    for (const char* host : {"", " ", "user:pass@web.example.test", "web/path", "a b"}) LAPILLI_CHECK(!value_of("SAMPLE_HOST", host));
    LAPILLI_CHECK(value_of("SAMPLE_PORT", "8080") == "8080");
    for (const char* port : {"", "0", "65536", "80a", "-1"}) LAPILLI_CHECK(!value_of("SAMPLE_PORT", port));
    LAPILLI_CHECK(value_of("SAMPLE_PUBLIC_URL", "https://web.example.test/app") == "https://web.example.test/app");
    for (const char* url : {"https://user:pass@web.example.test", "https://web.example.test/?token=a", "https://web.example.test/#a",
                            "postgres://db.example.test/a", "web.example.test"}) {
        LAPILLI_CHECK(!value_of("SAMPLE_PUBLIC_URL", url));
    }
    // Any other address must be a bare origin: what a path could carry stays with the Vault.
    LAPILLI_CHECK(value_of("SAMPLE_API_URL", "http://127.0.0.1:8080") == "http://127.0.0.1:8080");
    for (const char* url : {"https://hooks.example.test/services/a/b", "https://user@web.example.test", "mqtt://web.example.test",
                            "https://web.example.test?key=a"}) {
        LAPILLI_CHECK(!value_of("SAMPLE_API_URL", url));
    }
    LAPILLI_CHECK(value_of("SAMPLE_ENV", "production") == "production");
    LAPILLI_CHECK(!value_of("SAMPLE_ENV", std::string(33, 'a')));
    LAPILLI_CHECK(!value_of("SAMPLE_PORT", 8080));
    for (const char* limit : {"0", "30000", "2147483647"}) LAPILLI_CHECK(value_of("SAMPLE_TIMEOUT_MS", limit) == limit);
    for (const char* limit : {"", "-1", "2147483648", "1.5", "30s", " 5", "+5"}) LAPILLI_CHECK(!value_of("SAMPLE_TIMEOUT_MS", limit));
}

LAPILLI_TEST("catalog paths: the requirement is judged on the very value the child receives") {
    Fixture f;
    const auto child = [&](const char* name, const std::string& value) -> std::optional<std::string> {
        const Json service = {{"code", "plain"}, {"required_env", Json::array({name})}, {"env", {{name, value}}}};
        const auto needs = process::env_requirements(service, std::nullopt, Json::object());
        try {
            const std::string given = process::resolve_inject_env(service, f.context).at(name);
            LAPILLI_CHECK_EQ(needs.defaults.at(name), given);
            return given;
        } catch (const process::StartupEnvError& error) {
            LAPILLI_CHECK_EQ(std::string(error.what()), std::string("service plain missing required env: ") + name);
            LAPILLI_CHECK(!needs.defaults.contains(name));
            return std::nullopt;
        }
    };
    for (const char* name : {"SAMPLE_DATA_DIR", "SAMPLE_REVIEW_ROOT", "SAMPLE_CHILD_FILE"}) {
        for (const char* path : {R"(C:\Sample Data\web (1)\data)", R"(d:\)", "E:/Sample/data", R"(\\files\share\web data)", R"(C:\PROGRA~1\web)",
                                 R"(C:\サンプル\データ)", "/var/lib/sample", "./data", R"(..\web\data)", "../web/child.mjs"}) {
            LAPILLI_CHECK(child(name, path) == path);
        }
        for (const char* path : {"", " ", "data", "secret-value", "web/data", "C:", "C:data", R"(\data)", "...//x", "https://web.example.test/a",
                                 "file:///C:/a", "/a/user:pass@web.example.test", R"(\\user@files\share)", "/a;Password=b", "/a?key=b",
                                 "%APPDATA%/web", "${SAMPLE}/web", "/a/$HOME", "/a\nb", " /a", "/a ", "~/data"}) {
            LAPILLI_CHECK(!child(name, path));
        }
        LAPILLI_CHECK(!child(name, "/" + std::string(1024, 'a')));
    }
    LAPILLI_CHECK(child("SAMPLE_TIMEOUT_MS", "30000") == "30000");
    LAPILLI_CHECK(!child("SAMPLE_TIMEOUT_MS", "soon"));
}

LAPILLI_TEST("a public name is satisfied by the catalog; a secret one still needs the Vault") {
    Fixture f;
    Json service={{"code","plain"},{"required_env",{"SAMPLE_HOST","SAMPLE_PORT"}},
                  {"env",{{"SAMPLE_HOST","127.0.0.1"},{"SAMPLE_PORT","8080"},{"SAMPLE_DATABASE_URL","postgres://db.example.test/a"},
                          {"SAMPLE_API_KEY","static"},{"SAMPLE_BASE_URL","https://web.example.test/a"}}}};
    const auto env=process::resolve_inject_env(service,f.context);
    LAPILLI_CHECK(env.at("SAMPLE_HOST")=="127.0.0.1" && env.at("SAMPLE_PORT")=="8080");
    const auto refusal=[&]() -> std::string {
        try {
            process::resolve_inject_env(service,f.context);
        } catch (const std::runtime_error& error) {
            return error.what();
        }
        return "started";
    };
    service["required_env"]={"SAMPLE_HOST","SAMPLE_DATABASE_URL","SAMPLE_API_KEY","SAMPLE_BASE_URL"};
    LAPILLI_CHECK_EQ(refusal(),std::string("service plain missing required env: SAMPLE_DATABASE_URL, SAMPLE_API_KEY, SAMPLE_BASE_URL"));
    service["required_env"]={"SAMPLE_HOST"};
    service["env"]["SAMPLE_HOST"]="user:pass@web.example.test";
    LAPILLI_CHECK_EQ(refusal(),std::string("service plain missing required env: SAMPLE_HOST"));
    service["env"]["SAMPLE_HOST"]="127.0.0.1";
    // The service's own word wins over the name.
    service["requires_secret"]=Json::array({{{"service","x"},{"keys",{"SAMPLE_HOST"}}}});
    LAPILLI_CHECK_EQ(refusal(),std::string("service plain missing required Vault bindings or values: SAMPLE_HOST"));
}

LAPILLI_TEST("a public name keeps its order: Concordia, then the Vault, then the catalog") {
    Fixture f;
    const std::string iv(12,'i');
    std::string tag;
    const auto dek=*lapilli::crypto::from_hex(expected()["dek_hex"].get<std::string>());
    const auto sealed=secrets::aes_256_gcm_seal(dek,iv,"SAMPLE_HOST","vault.example.test",tag);
    auto document=lapilli::json::parse(test::fixture("crypto/vault.json"));
    document["entries"]["SAMPLE_HOST"]={{"sealed",{{"iv",lapilli::crypto::base64_encode(iv)},{"tag",lapilli::crypto::base64_encode(tag)},
                                                  {"ct",lapilli::crypto::base64_encode(sealed)}}},{"updated_at",1},{"visibility","secret"}};
    document["bindings"]["plain"]={"SAMPLE_HOST"};
    f.dir.write("vault/vault.json",lapilli::json::stringify(document));
    const Json service={{"code","plain"},{"required_env",{"SAMPLE_HOST"}},{"env",{{"SAMPLE_HOST","catalog.example.test"}}}};
    LAPILLI_CHECK(process::resolve_inject_env(service,f.context).at("SAMPLE_HOST")=="vault.example.test");
    Json runtime={{"SAMPLE_HOST","run.example.test"}};
    f.context.runtime_env=&runtime;
    LAPILLI_CHECK(process::resolve_inject_env(service,f.context).at("SAMPLE_HOST")=="run.example.test");
    f.context.runtime_env=nullptr;
    // Bound without a value stays a refusal: the catalog does not hide it.
    document["entries"].erase("SAMPLE_HOST");
    f.dir.write("vault/vault.json",lapilli::json::stringify(document));
    LAPILLI_CHECK_THROWS_AS(process::resolve_inject_env(service,f.context),std::runtime_error);
}

LAPILLI_TEST("what Excubitor hands every service satisfies a requirement, and it is what the child receives") {
    Fixture f;
    f.context.global_env={{"SAMPLE_ALLOWED_HOSTS",".example.test"},{"SAMPLE_BLANK"," "},{"SAMPLE_API_KEY","global"}};
    f.context.topology={{"SAMPLE_URL","http://localhost:4000"},{"SAMPLE_BASE_URL","http://localhost:4000/api"},
                        {"SAMPLE_BROKEN_URL","http://user:pass@localhost:4000"},{"SAMPLE_TOKEN","topology"}};
    Json service={{"code","plain"},{"required_env",{"SAMPLE_ALLOWED_HOSTS","SAMPLE_URL","SAMPLE_BASE_URL"}}};
    const auto env=process::resolve_inject_env(service,f.context);
    for (const auto& name:service["required_env"]) {
        const auto& source=f.context.global_env.contains(name.get<std::string>())?f.context.global_env:f.context.topology;
        LAPILLI_CHECK(env.at(name.get<std::string>())==source.at(name.get<std::string>()));
    }
    const auto refused=[&](const char* name) {
        service["required_env"]=Json::array({name});
        try {
            process::resolve_inject_env(service,f.context);
        } catch (const std::runtime_error& error) {
            return std::string(error.what())==std::string("service plain missing required env: ")+name;
        }
        return false;
    };
    for (const char* name:{"SAMPLE_BLANK","SAMPLE_API_KEY","SAMPLE_BROKEN_URL","SAMPLE_TOKEN","SAMPLE_ABSENT"}) LAPILLI_CHECK(refused(name));
    // The child gets the catalog's own value, so that one is judged, not the topology's behind it.
    service["env"]={{"SAMPLE_URL","https://user:pass@web.example.test"}};
    LAPILLI_CHECK(refused("SAMPLE_URL"));
    service["env"]={{"SAMPLE_BASE_URL",""}};
    LAPILLI_CHECK(refused("SAMPLE_BASE_URL"));
}
