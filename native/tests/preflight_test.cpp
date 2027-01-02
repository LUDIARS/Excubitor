// Domain: startup-preflight
// The startup preflight end to end over a scratch machine: catalogs, a sealed Vault, a listing of
// ports and a stand-in for Cloudflare. Acceptance cases: spec/feature/startup-preflight.md.
#include "backend/preflight_route.hpp"
#include "preflight/cli.hpp"
#include "preflight/launch_arguments.hpp"
#include "preflight/origin_checks.hpp"
#include "preflight/platform.hpp"
#include "preflight/preflight.hpp"
#include "preflight/service_checks.hpp"
#include "secrets/cipher.hpp"
#include "secrets/key_store.hpp"
#include "support/test_support.hpp"
#include "vault/vault.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/test/check.hpp>

#include <algorithm>
#include <atomic>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

using namespace excubitor;
using excubitor::test::FakeEnv;
using excubitor::test::TempDir;
using lapilli::Json;
using preflight::Status;

namespace {

namespace http = lapilli::http;

constexpr const char* kTunnel = "11111111-2222-3333-4444-555555555555";
constexpr const char* kSecretValue = "sentinel-secret-value";

const std::string& data_key() {
    static const std::string key(32, 'k');
    return key;
}

/** One machine: <dir>/Excubitor, its sibling repositories, a Vault, and what is listening. */
struct World {
    TempDir dir;
    FakeEnv env;
    Json vault{{"version", 1},          {"entries", Json::object()}, {"bindings", Json::object()},
               {"overrides", Json::object()}, {"source_peer_id", nullptr}, {"cache", Json::object()}};
    preflight::PortView ports{std::vector<process::PortListener>{}, [](long long pid) { return pid == 777; }};
    std::vector<http::ClientRequest> requests;
    std::function<http::ClientResponse(const http::ClientRequest&)> answer;

    World() {
        dir.write("Excubitor/excubitor.config.yaml", "global: {}\n");
        dir.write("Excubitor/data/.keep", "");
        for (const char* name : {"bin/node", "bin/node.exe"}) program(name);
        env.set("PATH", dir.file("bin"));
        env.set("EXCUBITOR_CONFIG_PATH", dir.file("secret/config.enc"));
        env.set("EXCUBITOR_MASTER_KEY", "test-master");
        env.set("EXCUBITOR_VAULT_DIR", dir.file("secret"));
    }

    void program(const std::string& relative) const {
        dir.write(relative, "stand-in");
        std::filesystem::permissions(lapilli::fs::from_utf8(dir.file(relative)), std::filesystem::perms::owner_all);
    }
    /** A sibling repository that owns `services` (YAML list items). */
    void repository(const std::string& name, const std::string& services) const {
        dir.write(name + "/.git/config", "[remote \"origin\"]\n\turl = https://github.com/LUDIARS/" + name + ".git\n");
        dir.write(name + "/excubitor.catalog.yaml", "services:\n" + services);
    }
    void store(const std::string& name, const std::string& value) {
        const std::string iv(12, 'i');
        std::string tag;
        const std::string sealed = secrets::aes_256_gcm_seal(data_key(), iv, name, value, tag);
        vault["entries"][name] = Json{{"sealed", Json{{"iv", lapilli::crypto::base64_encode(iv)},
                                                      {"tag", lapilli::crypto::base64_encode(tag)},
                                                      {"ct", lapilli::crypto::base64_encode(sealed)}}},
                                      {"updated_at", 1},
                                      {"visibility", "secret"}};
    }
    void save_vault() const {
        dir.write("secret/vault.json", lapilli::json::stringify(vault));
        const auto [kind, path] = secrets::key_location(dir.file("secret"), "vault.key");
        const std::string key = lapilli::crypto::base64_encode(
            kind == secrets::KeyStoreKind::dpapi ? secrets::dpapi_protect(data_key()) : data_key());
        lapilli::fs::write_file(lapilli::fs::from_utf8(path), key, true);
        std::filesystem::permissions(lapilli::fs::from_utf8(path),
                                     std::filesystem::perms::owner_read | std::filesystem::perms::owner_write);
    }
    void listen(int port, long long pid = 4242) { ports.listeners->push_back(process::PortListener{port, {pid}, {"holder"}, {process::PortBinding{"0.0.0.0", pid, "holder"}}}); }

    [[nodiscard]] preflight::Report check(std::vector<std::string> codes, bool external = false) {
        const preflight::Context context{env,
                                         dir.file("Excubitor"),
                                         dir.file("bin"),
                                         "caller",
                                         [this] { return ports; },
                                         [this](const http::ClientRequest& request) {
                                             requests.push_back(request);
                                             return answer(request);
                                         }};
        return preflight::run({std::move(codes), external}, context);
    }

    /** Every file below the scratch folder with its bytes. */
    [[nodiscard]] std::map<std::string, std::string> files() const {
        std::map<std::string, std::string> out;
        const auto root = lapilli::fs::from_utf8(dir.str());
        for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
            out[lapilli::fs::to_posix(entry.path())] =
                entry.is_regular_file() ? lapilli::fs::read_file_or_throw(entry.path(), 1u << 20) : "<folder>";
        }
        return out;
    }
};

const preflight::Target& target(const preflight::Report& report, std::string_view code) {
    const auto found = std::ranges::find(report.targets, code, &preflight::Target::code);
    if (found == report.targets.end()) throw std::runtime_error("no target " + std::string(code));
    return *found;
}

/** "status" of each check with that id and subject, in order. */
std::string states(const preflight::Target& in, const std::string& id, const std::string& subject) {
    std::string out;
    for (const auto& check : in.checks) {
        if (check.id == id && check.subject == subject) out += (out.empty() ? "" : ",") + std::string(to_string(check.status));
    }
    return out;
}

std::string failures(const preflight::Target& in) {
    std::string out;
    for (const auto& check : in.checks) {
        if (check.status == Status::fail) out += check.id + "|" + check.subject + ";";
    }
    return out;
}

/** A service that has everything. */
void add_ready_service(World& world, const std::string& extra = "") {
    world.repository("Ready", "  - {code: ready, name: Ready, runtime: node, cwd: '${ARS_ROOT}/Ready', command: node main.js, port: 45001, "
                              "required_env: [API_KEY]" + extra + "}\n");
    world.dir.write("Ready/main.js", "");
    world.store("API_KEY", kSecretValue);
    world.vault["bindings"]["ready"] = Json::array({"API_KEY"});
    world.save_vault();
}

/** An intrusion configuration that adopts one public rule, and its live copy. */
struct Origin {
    Json rule{{"hostname", "app.example.test"}, {"path", "/api"}, {"service", "http://127.0.0.1:9000"}};
    Json live{{"ingress", Json::array()}, {"originRequest", Json{{"noTLSVerify", false}}}};

    explicit Origin(World& world) {
        world.repository("Excubitor", "  - {code: excubitor, name: Excubitor, runtime: node, port: 45100, "
                                      "ports: [{role: public-ingress, port: 45101}]}\n");
        live["ingress"] = Json::array({rule, Json{{"service", "http_status:404"}}});
        const Json route{{"hostname", "app.example.test"},
                         {"path", "/api"},
                         {"routeKey", "r-app.intrusion.invalid"},
                         {"service", "app"},
                         {"origin", "http://127.0.0.1:9000"},
                         {"adoptExisting", Json{{"tunnelId", kTunnel}, {"sourceHash", preflight::public_rule_hash(rule, live)}}}};
        const Json config{{"site", "test"},
                          {"routes", Json::array({route})},
                          {"tunnels", Json::array({Json{{"id", kTunnel}, {"hostnames", Json::array({"app.example.test"})}}})}};
        world.dir.write("Excubitor/data/intrusion-config.json", lapilli::json::stringify(config));
        world.env.set("EXCUBITOR_CF_TUNNEL_ALLOWED_HOSTNAMES", "app.example.test");
        world.store("CF_API_TOKEN", kSecretValue);
        world.store("CF_ACCOUNT_ID", "account0001");
        world.store("EXCUBITOR_SECURITY_DISCORD_WEBHOOK", "https://discord.example.test/hook");
        world.save_vault();
        serve(world);
    }
    void serve(World& world) const {
        const std::string body = lapilli::json::stringify(Json{{"success", true}, {"result", Json{{"config", live}}}});
        world.answer = [body](const http::ClientRequest&) { return http::ClientResponse{200, {}, body, {}, false}; };
    }
};

http::ClientResponse reply(int status, const std::string& body) { return {status, {}, body, {}, false}; }

} // namespace

LAPILLI_TEST("every gap of a service comes back at once, and the exit code says so") {
    World world;
    world.repository("Demo", "  - {code: demo, name: Demo, runtime: node, cwd: '${ARS_ROOT}/Demo/absent', command: missing-tool main.js, "
                             "port: 45001, ports: [{role: admin, port: 45002}], required_env: [DATABASE_URL, API_KEY]}\n");
    world.listen(45002);
    const auto report = world.check({"demo"});
    const auto& demo = target(report, "demo");
    LAPILLI_CHECK_EQ(states(demo, "path.cwd", world.dir.file("Demo/absent")), std::string("fail"));
    LAPILLI_CHECK_EQ(states(demo, "launch.command", "missing-tool"), std::string("fail"));
    LAPILLI_CHECK_EQ(states(demo, "env.required", "DATABASE_URL"), std::string("fail"));
    LAPILLI_CHECK_EQ(states(demo, "env.required", "API_KEY"), std::string("fail"));
    LAPILLI_CHECK_EQ(states(demo, "port.in_use", "admin:45002"), std::string("fail"));
    LAPILLI_CHECK_EQ(states(demo, "port.in_use", "service:45001"), std::string("ok"));
    LAPILLI_CHECK_EQ(preflight::exit_code(result_of(report)), 1);
}

LAPILLI_TEST("a service with everything in place passes, and nothing on disk changes") {
    World world;
    add_ready_service(world);
    const auto before = world.files();
    const auto report = world.check({"ready"});
    LAPILLI_CHECK_EQ(failures(target(report, "ready")), std::string());
    LAPILLI_CHECK_EQ(preflight::exit_code(result_of(report)), 0);
    (void)world.check({});
    LAPILLI_CHECK(world.files() == before);
}

LAPILLI_TEST("each bound name tells its own reason, and no value is printed") {
    World world;
    add_ready_service(world);
    world.repository("Ready", "  - {code: ready, name: Ready, runtime: node, cwd: '${ARS_ROOT}/Ready', command: node main.js, "
                              "required_env: [API_KEY, BLANK_KEY, LOST_KEY, BROKEN_KEY]}\n");
    world.store("BLANK_KEY", "   ");
    world.store("BROKEN_KEY", kSecretValue);
    world.vault["entries"]["BROKEN_KEY"]["sealed"] = world.vault["entries"]["API_KEY"]["sealed"];
    world.vault["bindings"]["ready"] = Json::array({"API_KEY", "BLANK_KEY", "LOST_KEY", "BROKEN_KEY"});
    world.save_vault();
    const auto report = world.check({"ready", "excubitor"});
    const auto& ready = target(report, "ready");
    LAPILLI_CHECK_EQ(states(ready, "env.required", "API_KEY"), std::string("ok"));
    std::vector<std::string> reasons;
    for (const auto& check : ready.checks) {
        if (check.id == "vault.binding" && check.status == Status::fail) reasons.push_back(check.message);
    }
    std::ranges::sort(reasons);
    LAPILLI_CHECK_EQ(reasons.size(), 3u);
    LAPILLI_CHECK(std::ranges::adjacent_find(reasons) == reasons.end());
    LAPILLI_CHECK_EQ(states(target(report, "excubitor"), "self.vault", ""), std::string("fail"));
    const std::string output = lapilli::json::stringify(to_json(report)) + render(report);
    LAPILLI_CHECK(output.find(kSecretValue) == std::string::npos);
    LAPILLI_CHECK(output.find("API_KEY") != std::string::npos);
}

LAPILLI_TEST("values held by the source peer are unknown, not missing, and the peer is not asked") {
    World world;
    add_ready_service(world);
    world.vault["bindings"] = Json::object();
    world.vault["source_peer_id"] = "peer-a";
    world.save_vault();
    const auto before = world.files();
    const auto report = world.check({"ready"});
    const bool asks = preflight::platform::asks_source_peer();  // Elsewhere the start has no peer to ask.
    LAPILLI_CHECK_EQ(states(target(report, "ready"), "env.required", "API_KEY"), std::string(asks ? "unknown" : "fail"));
    LAPILLI_CHECK_EQ(preflight::exit_code(result_of(report)), asks ? 3 : 1);
    LAPILLI_CHECK(world.requests.empty());
    LAPILLI_CHECK(world.files() == before);
}

LAPILLI_TEST("ports: the primary one may be this service, the others are not freed, a forwarder never is") {
    World world;
    add_ready_service(world, ", ports: [{role: admin, port: 45002}]");
    world.listen(45001);
    world.listen(45002);
    auto report = world.check({"ready"});
    LAPILLI_CHECK_EQ(states(target(report, "ready"), "port.in_use", "service:45001"), std::string("warn"));
    LAPILLI_CHECK_EQ(states(target(report, "ready"), "port.in_use", "admin:45002"), std::string("warn"));
    world.ports.listeners->clear();
    world.listen(45001, 777);
    report = world.check({"ready"});
    LAPILLI_CHECK_EQ(states(target(report, "ready"), "port.in_use", "service:45001"), std::string("fail"));
    world.ports.listeners.reset();
    report = world.check({"ready"});
    LAPILLI_CHECK_EQ(states(target(report, "ready"), "port.in_use", "service:45001"), std::string("unknown"));
}

LAPILLI_TEST("dependencies are checked too and count through the service that needs them") {
    World world;
    world.repository("Chain", "  - {code: front, name: F, runtime: node, cwd: '${ARS_ROOT}/Chain', command: node main.js, depends_on: [middle, gone, off]}\n"
                              "  - {code: middle, name: M, runtime: node, cwd: '${ARS_ROOT}/Chain', command: node main.js, port: 45010, depends_on: [back]}\n"
                              "  - {code: back, name: B, runtime: node, cwd: '${ARS_ROOT}/Chain', command: node absent.js}\n"
                              "  - {code: off, name: O, runtime: node, disabled: true}\n");
    world.dir.write("Chain/main.js", "");
    auto report = world.check({"front"});
    LAPILLI_CHECK_EQ(failures(target(report, "front")), std::string("dependency|middle;dependency|gone;dependency|off;"));
    LAPILLI_CHECK(!target(report, "back").requested);
    LAPILLI_CHECK_EQ(failures(target(report, "back")), "build.artifact|" + lapilli::fs::to_utf8(lapilli::fs::from_utf8(world.dir.file("Chain/absent.js")).make_preferred()) + ";");
    world.listen(45010);
    report = world.check({"front"});
    LAPILLI_CHECK_EQ(states(target(report, "front"), "dependency", "middle"), std::string("ok"));
}

LAPILLI_TEST("an unknown code fails alone; without codes only what can be started is checked") {
    World world;
    add_ready_service(world);
    world.repository("Other", "  - {code: site, name: S, runtime: external}\n  - {code: off, name: O, runtime: node, disabled: true}\n");
    const auto report = world.check({"nope", "ready"});
    LAPILLI_CHECK_EQ(failures(target(report, "nope")), std::string("service.catalog|nope;"));
    LAPILLI_CHECK_EQ(failures(target(report, "ready")), std::string());
    std::string codes;
    for (const auto& item : world.check({}).targets) codes += item.code + ",";
    LAPILLI_CHECK_EQ(codes, std::string("excubitor,ready,"));
}

LAPILLI_TEST("node --run names a script of package.json, not a file") {
    World world;
    world.repository("Web", "  - {code: web, name: W, runtime: node, cwd: '${ARS_ROOT}/Web', command: 'node --run start:server'}\n"
                            "  - {code: inner, name: I, runtime: node, cwd: '${ARS_ROOT}/Web/packages/api', command: 'node --run=start:server'}\n"
                            "  - {code: typo, name: T, runtime: node, cwd: '${ARS_ROOT}/Web', command: 'node --run strat'}\n"
                            "  - {code: user, name: U, runtime: node, cwd: '${ARS_ROOT}/Web', command: node main.js, depends_on: [web]}\n");
    world.dir.write("Web/package.json", R"({"scripts":{"start:server":"node main.js"}})");
    world.dir.write("Web/packages/api/.keep", "");
    world.dir.write("Web/main.js", "");
    const auto report = world.check({"web", "inner", "typo", "user"});
    for (const char* code : {"web", "inner"}) {
        LAPILLI_CHECK_EQ(failures(target(report, code)), std::string());
        LAPILLI_CHECK_EQ(states(target(report, code), "launch.script", "start:server"), std::string("ok"));
    }
    LAPILLI_CHECK_EQ(failures(target(report, "typo")), std::string("launch.script|strat;"));
    LAPILLI_CHECK_EQ(states(target(report, "user"), "dependency", "web"), std::string("warn"));
}

LAPILLI_TEST("npm: a start without a script uses server.js, and another package's script is not judged here") {
    World world;
    for (const char* name : {"bin/npm", "bin/npm.exe"}) world.program(name);
    world.repository("Web", "  - {code: plain, name: P, runtime: node, cwd: '${ARS_ROOT}/Web', command: npm start}\n"
                            "  - {code: space, name: S, runtime: node, cwd: '${ARS_ROOT}/Web', command: npm run serve --workspace=api}\n"
                            "  - {code: absent, name: A, runtime: node, cwd: '${ARS_ROOT}/Web', command: npm run serve}\n");
    world.dir.write("Web/package.json", R"({"scripts":{}})");
    world.dir.write("Web/server.js", "");
    const auto report = world.check({"plain", "space", "absent"});
    LAPILLI_CHECK_EQ(states(target(report, "plain"), "launch.script", "start"), std::string("ok"));
    LAPILLI_CHECK_EQ(states(target(report, "space"), "launch.script", "serve"), std::string("unknown"));
    LAPILLI_CHECK_EQ(states(target(report, "absent"), "launch.script", "serve"), std::string("fail"));
}

LAPILLI_TEST("launch_entry: an option's value is never taken for the file") {
    using preflight::Entry;
    using enum Entry::Kind;
    struct Case {
        std::string program;
        std::vector<std::string> args;
        Entry expected;
    };
    const std::vector<Case> cases{
        {"node", {"main.js", "--run", "x"}, {file, "main.js"}},
        {"node", {"--enable-source-maps", "--run", "serve", "--", "--port", "1"}, {script, "serve"}},
        {"node", {"--run=serve"}, {script, "serve"}},
        {"node", {"--run"}, {}},
        {"node", {"--env-file", ".env", "main.js"}, {file, "main.js"}},
        {"node", {"--env-file=.env", "main.js"}, {file, "main.js"}},
        {"node", {"--import", "tsx", "src/main.ts"}, {file, "src/main.ts"}},
        {"node", {"--title", "web", "--", "main.js"}, {file, "main.js"}},
        {"node", {"-e", "1"}, {}},
        {"node", {"--eval=1", "main.js"}, {}},
        {"node", {"-"}, {}},
        {"python3", {"-X", "utf8", "-u", "main.py"}, {file, "main.py"}},
        {"python3", {"-Xutf8", "main.py"}, {file, "main.py"}},
        {"python", {"-um", "service.main"}, {}},
        {"py", {"-3.12", "main.py"}, {file, "main.py"}},
        {"npm", {"run", "serve", "--", "--prefix", "x"}, {script, "serve"}},
        {"npm", {"run", "serve", "--if-present"}, {}},
        {"npm", {"run", "--prefix", "web", "serve"}, {other_package, ""}},
        {"npm", {"run", "--silent", "serve"}, {}},
        {"pnpm", {"start"}, {script, "start"}},
        {"tsx", {"src/main.ts"}, {}},
    };
    for (const auto& item : cases) LAPILLI_CHECK(preflight::launch_entry(item.program, item.args) == item.expected);
}

LAPILLI_TEST("a public setting in the catalog satisfies its requirement, a secret name there does not") {
    World world;
    world.repository("Web", "  - {code: web, name: W, runtime: node, cwd: '${ARS_ROOT}/Web', command: node main.js, "
                            "env: {SAMPLE_HOST: 127.0.0.1, SAMPLE_API_KEY: static, SAMPLE_DATABASE_URL: 'postgres://db.example.test/a'}, "
                            "required_env: [SAMPLE_HOST, SAMPLE_API_KEY, SAMPLE_DATABASE_URL]}\n");
    world.dir.write("Web/main.js", "");
    const auto report = world.check({"web"});
    LAPILLI_CHECK_EQ(states(target(report, "web"), "env.required", "SAMPLE_HOST"), std::string("ok"));
    LAPILLI_CHECK_EQ(failures(target(report, "web")), std::string("env.required|SAMPLE_API_KEY;env.required|SAMPLE_DATABASE_URL;"));
}

LAPILLI_TEST("places and time limits in the catalog satisfy their requirement, Windows paths included") {
    World world;
    world.repository("Web", "  - {code: web, name: W, runtime: node, cwd: '${ARS_ROOT}/Web', command: node main.js, "
                            "env: {SAMPLE_DATA_DIR: 'C:\\Sample Data\\web', SAMPLE_REVIEW_ROOT: '${ARS_ROOT}/Web', "
                            "SAMPLE_CHILD_FILE: '${SAMPLE}/child.mjs', SAMPLE_TIMEOUT_MS: '30000', SAMPLE_TOKEN_FILE: '/a/b'}, "
                            "required_env: [SAMPLE_DATA_DIR, SAMPLE_REVIEW_ROOT, SAMPLE_CHILD_FILE, SAMPLE_TIMEOUT_MS, SAMPLE_TOKEN_FILE]}\n");
    world.dir.write("Web/main.js", "");
    const auto report = world.check({"web"});
    for (const char* name : {"SAMPLE_DATA_DIR", "SAMPLE_REVIEW_ROOT", "SAMPLE_TIMEOUT_MS"}) {
        LAPILLI_CHECK_EQ(states(target(report, "web"), "env.required", name), std::string("ok"));
    }
    LAPILLI_CHECK_EQ(failures(target(report, "web")), std::string("env.required|SAMPLE_CHILD_FILE;env.required|SAMPLE_TOKEN_FILE;"));
}

LAPILLI_TEST("the global env and the topology satisfy a requirement as they do at a start") {
    World world;
    world.dir.write("Excubitor/excubitor.config.yaml", "global: {env: {SAMPLE_ALLOWED_HOSTS: .example.test}}\n");
    world.repository("Web", "  - {code: api, name: A, runtime: node, cwd: '${ARS_ROOT}/Web', command: node main.js, port: 45020, "
                            "provides: {SAMPLE_BASE_URL: 'http://${host}:${port}'}}\n"
                            "  - {code: web, name: W, runtime: node, cwd: '${ARS_ROOT}/Web', command: node main.js, "
                            "env: {SAMPLE_PUBLIC_URL: 'https://user:pass@web.example.test'}, "
                            "required_env: [SAMPLE_ALLOWED_HOSTS, SAMPLE_BASE_URL, API_URL, SAMPLE_PUBLIC_URL, OTHER_URL]}\n");
    world.dir.write("Web/main.js", "");
    const auto report = world.check({"web"});
    for (const char* name : {"SAMPLE_ALLOWED_HOSTS", "SAMPLE_BASE_URL", "API_URL"}) {
        LAPILLI_CHECK_EQ(states(target(report, "web"), "env.required", name), std::string("ok"));
    }
    LAPILLI_CHECK_EQ(failures(target(report, "web")), std::string("env.required|SAMPLE_PUBLIC_URL;env.required|OTHER_URL;"));
    LAPILLI_CHECK(lapilli::json::stringify(to_json(report)).find("user:pass") == std::string::npos);
}

LAPILLI_TEST("Excubitor itself: broken stores and settings are named without stopping at the first") {
    World world;
    world.dir.write("Excubitor/data/local-control-state.json", "{broken");
    world.dir.write("Excubitor/data/excubitor.sqlite", "not a database at all");
    world.dir.write("secret/config.enc", "{}");
    world.dir.write("secret/vault.json", "{}");
    world.env.set("EXCUBITOR_PORT", "70000");
    world.env.set("EXCUBITOR_BACKEND_READINESS_TIMEOUT_MS", "5");
    const auto report = world.check({"excubitor"});
    const auto& self = target(report, "excubitor");
    const std::string failed = failures(self);
    for (const char* id : {"self.artifact|", "self.port|", "self.state|", "self.database|", "self.config|", "self.vault|"}) {
        LAPILLI_CHECK(failed.find(id) != std::string::npos);
    }
    LAPILLI_CHECK_EQ(states(self, "self.settings", "EXCUBITOR_BACKEND_READINESS_TIMEOUT_MS"), std::string("warn"));
}

LAPILLI_TEST("Excubitor itself passes when a restart has what it needs") {
    World world;
    Origin origin(world);
    std::filesystem::remove(lapilli::fs::from_utf8(world.dir.file("Excubitor/data/intrusion-config.json")));
    world.program("bin/excubitor-supervisor");
    world.program("bin/excubitor-backend");
    world.program("bin/excubitor-supervisor.exe");
    world.program("bin/excubitor-backend.exe");
    world.env.set("EXCUBITOR_PORT", "45100");
    const auto report = world.check({"excubitor"});
    LAPILLI_CHECK_EQ(failures(target(report, "excubitor")), std::string());
    LAPILLI_CHECK_EQ(preflight::exit_code(result_of(report)), 0);
}

LAPILLI_TEST("a key other users can read is a gap: the start refuses it") {
    if (!preflight::platform::creates_missing_keys()) return;  // Only the Linux start looks at the key's mode.
    World world;
    add_ready_service(world);
    std::filesystem::permissions(world.dir.file("secret/vault.key"), std::filesystem::perms::others_read, std::filesystem::perm_options::add);
    LAPILLI_CHECK_EQ(states(target(world.check({"excubitor"}), "excubitor"), "self.vault_key", ""), std::string("fail"));
}

LAPILLI_TEST("public routes: matched, missing, repeated and changed") {
    World world;
    Origin origin(world);
    const std::string route = "app.example.test/api";
    auto states_of = [&](const char* id) { return states(target(world.check({"excubitor"}, true), "excubitor"), id, route); };
    LAPILLI_CHECK_EQ(states_of("origin.rule") + "/" + states_of("origin.policy"), std::string("ok/ok"));
    LAPILLI_CHECK_EQ(world.requests.front().method, std::string("GET"));
    LAPILLI_CHECK_EQ(world.requests.size(), 2u);

    origin.live["ingress"][0]["service"] = "http://127.0.0.1:9999";
    origin.serve(world);
    LAPILLI_CHECK_EQ(states_of("origin.rule") + "/" + states_of("origin.policy"), std::string("ok/fail"));
    origin.live["ingress"] = Json::array({origin.rule, origin.rule});
    origin.serve(world);
    LAPILLI_CHECK_EQ(states_of("origin.rule"), std::string("fail"));
    origin.live["ingress"] = Json::array();
    origin.serve(world);
    LAPILLI_CHECK_EQ(states_of("origin.rule"), std::string("fail"));
}

LAPILLI_TEST("public routes: an approval that was recorded replaces the original proof") {
    World world;
    Origin origin(world);
    origin.live["ingress"][0]["service"] = "http://127.0.0.1:45101";
    origin.serve(world);
    const std::string known = preflight::public_rule_hash(origin.live["ingress"][0], origin.live);
    const Json receipts{{std::string(kTunnel) + "/r-app.intrusion.invalid",
                         Json{{"fingerprint", std::string(64, 'a')}, {"hashes", Json::array({std::string(64, 'b'), known})}}}};
    world.dir.write("Excubitor/data/intrusion-origin-approvals.json",
                    lapilli::json::stringify(Json{{"version", 1}, {"receipts", receipts}}));
    LAPILLI_CHECK_EQ(states(target(world.check({"excubitor"}, true), "excubitor"), "origin.policy", "app.example.test/api"),
                     std::string("ok"));
    world.dir.write("Excubitor/data/intrusion-origin-approvals.json", "{}");
    const auto report = world.check({"excubitor"}, true);
    LAPILLI_CHECK_EQ(states(target(report, "excubitor"), "origin.approvals", ""), std::string("fail"));
    LAPILLI_CHECK_EQ(states(target(report, "excubitor"), "origin.policy", "app.example.test/api"), std::string("unknown"));
}

LAPILLI_TEST("public routes: what could not be read is unknown, never a failed rule") {
    World world;
    Origin origin(world);
    const std::string route = "app.example.test/api";
    const std::vector<std::pair<std::function<http::ClientResponse(const http::ClientRequest&)>, std::string>> cases{
        {[](const auto&) { return reply(401, kSecretValue); }, "http_401"},
        {[](const auto&) { return reply(503, "{}"); }, "http_503"},
        {[](const auto&) { return reply(200, std::string("<html>") + kSecretValue); }, "unreadable_response"},
        {[](const auto&) { return reply(200, R"({"success":true,"result":{}})"); }, "unreadable_response"},
        {[](const auto&) { return reply(200, R"({"success":false,"result":null})"); }, "api_error"},
        {[](const auto&) -> http::ClientResponse { throw http::FetchError(http::FetchErrorKind::timeout, kSecretValue); }, "timeout"},
    };
    for (const auto& [answer, reason] : cases) {
        world.answer = answer;
        const auto report = world.check({"excubitor"}, true);
        const auto& self = target(report, "excubitor");
        LAPILLI_CHECK_EQ(states(self, "origin.rule", route), std::string("unknown"));
        const std::string output = lapilli::json::stringify(to_json(report));
        LAPILLI_CHECK(output.find(reason) != std::string::npos);
        LAPILLI_CHECK(output.find(kSecretValue) == std::string::npos);
    }
    world.requests.clear();
    const auto quiet = world.check({"excubitor"});
    LAPILLI_CHECK(world.requests.empty());
    LAPILLI_CHECK_EQ(states(target(quiet, "excubitor"), "origin.rule", route), std::string("unknown"));
}

LAPILLI_TEST("public_rule_hash: the Node version's proof (sorted keys, null without a general option)") {
    // node -e: sha256(JSON.stringify(canonical({rule, originRequest: config.originRequest ?? null})))
    LAPILLI_CHECK_EQ(preflight::public_rule_hash(Json{{"service", "http://127.0.0.1:1"}, {"hostname", "a.test"}}, Json::object()),
                     lapilli::crypto::sha256_hex(R"({"originRequest":null,"rule":{"hostname":"a.test","service":"http://127.0.0.1:1"}})"));
}

LAPILLI_TEST("the command line: arguments, the folder, JSON on one line and the four exit codes") {
    preflight::Request seen;
    std::string root;
    Status status = Status::ok;
    const auto run = [&](const preflight::Request& request, const std::string& folder) {
        seen = request;
        root = folder;
        preflight::Target item{preflight::Target::Kind::service, "demo", "node", true, {{"launch.plan", status, "", "x"}}};
        return preflight::Report{"2026-01-01T00:00:00.000Z", "caller", request.external, {item}};
    };
    TempDir dir;
    auto result = preflight::run_cli({"demo", "--external", "--json", "--root=" + dir.str()}, dir.str(), run);
    LAPILLI_CHECK_EQ(result.exit_code, 0);
    LAPILLI_CHECK(seen.external && seen.codes == std::vector<std::string>{"demo"});
    LAPILLI_CHECK_EQ(std::ranges::count(result.out, '\n'), 1);
    LAPILLI_CHECK_EQ(lapilli::json::parse(result.out).at("schema").get<std::string>(), std::string("excubitor.preflight/1"));
    status = Status::fail;
    LAPILLI_CHECK_EQ(preflight::run_cli({}, dir.str(), run).exit_code, 1);
    status = Status::unknown;
    LAPILLI_CHECK_EQ(preflight::run_cli({}, dir.str(), run).exit_code, 3);
    status = Status::warn;
    LAPILLI_CHECK_EQ(preflight::run_cli({}, dir.str(), run).exit_code, 0);
    for (const std::string bad : {"--fast", "--root=", "-x", ""}) LAPILLI_CHECK_EQ(preflight::run_cli({bad}, dir.str(), run).exit_code, 2);
    LAPILLI_CHECK_EQ(preflight::run_cli(std::vector<std::string>(65, "a"), dir.str(), run).exit_code, 2);
}

LAPILLI_TEST("GET /api/v1/preflight: loopback only, strict query, one at a time") {
    backend::LocalRequest request;
    request.method = "GET";
    request.path = std::string(backend::kPreflightPath);
    request.target = request.path + "?codes=a,b&external=true";
    request.host = "127.0.0.1:17332";
    request.verified_loopback = true;
    std::atomic<bool> busy{false};
    preflight::Request seen;
    const auto run = [&](const preflight::Request& asked) {
        seen = asked;
        return preflight::Report{"2026-01-01T00:00:00.000Z", "backend", asked.external, {}};
    };
    const auto ask = [&](const backend::LocalRequest& r) { return backend::serve_preflight(r, busy, run); };
    LAPILLI_CHECK_EQ(ask(request).status, 200);
    LAPILLI_CHECK(seen.external && seen.codes == (std::vector<std::string>{"a", "b"}));
    for (const char* query : {"?codes=", "?codes=a,,b", "?codes=a&codes=b", "?external=1", "?other=1", "?codes=a%0Ab"}) {
        auto bad = request;
        bad.target = bad.path + query;
        LAPILLI_CHECK_EQ(ask(bad).status, 400);
    }
    auto remote = request;
    remote.verified_loopback = false;
    LAPILLI_CHECK_EQ(ask(remote).status, 403);
    auto forwarded = request;
    forwarded.proxied = true;
    LAPILLI_CHECK_EQ(ask(forwarded).status, 403);
    auto foreign = request;
    foreign.origin = "https://elsewhere.example";
    LAPILLI_CHECK_EQ(ask(foreign).status, 403);
    busy = true;
    LAPILLI_CHECK_EQ(ask(request).status, 409);
    busy = false;
    const auto broken = backend::serve_preflight(request, busy, [](const auto&) -> preflight::Report { throw std::runtime_error(kSecretValue); });
    LAPILLI_CHECK_EQ(broken.status, 503);
    LAPILLI_CHECK(broken.body.find(kSecretValue) == std::string::npos);
    LAPILLI_CHECK(!busy);
}
