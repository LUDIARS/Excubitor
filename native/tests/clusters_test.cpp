// Domain: local-postgres
// Stage 6f: the databases of this PC (src/secret-launcher, local-postgres, garnet-app, garnet-test, pg-test, test-clusters and their tests).
// With a real PostgreSQL and against the Node version: tests/parity/clusters-parity.mjs.
#include "backend/cluster_routes.hpp"
#include "common/node_path.hpp"
#include "garnet/server.hpp"
#include "local_postgres/archive.hpp"
#include "local_postgres/cluster.hpp"
#include "local_postgres/credentials.hpp"
#include "local_postgres/roles.hpp"
#include "local_postgres/windows_service.hpp"
#include "process/breakaway.hpp"
#include "process/service_spawn.hpp"
#include "secret_launcher/launch.hpp"
#include "secret_launcher/private_dir.hpp"
#include "secret_launcher/redactor.hpp"
#include "secret_launcher/secret_file.hpp"
#include "support/test_support.hpp"
#include "test_clusters/pg_test.hpp"
#include "vault/vault_doc.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>
#include <lapilli/text.hpp>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <map>
#include <regex>
#include <string>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using namespace excubitor;
namespace pg = excubitor::local_postgres;
namespace sl = excubitor::secret_launcher;
using lapilli::Json;

namespace {

/** Started with FAKE_PROGRAM set, this test is the program that a launch starts. Before any test runs. */
const bool kNotTheProgram = [] {
    const auto mode = env::get("FAKE_PROGRAM");
    if (!mode) return true;
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (*mode == "copy") {
        std::cout << std::cin.rdbuf() << std::flush;
        std::_Exit(0);
    }
    const auto file = env::get("FAKE_FILE");
    std::cout << "secret env: " << env::get("DEMO_PASSWORD").value_or("none") << "\n";
    if (file) std::cout << "file: " << lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(*file), 4096) << "\n";
    std::cout.flush();
    if (*mode == "fail") {
        std::cerr << "cannot go on" << std::endl;
        std::_Exit(3);
    }
    if (*mode == "stay") std::this_thread::sleep_for(std::chrono::seconds(60));
    std::_Exit(0);
}();

const std::string kPassword = "launch-Password_0123456789";

struct Launch {
    test::TempDir dir;
    std::string text;
    sl::LaunchOptions options;

    explicit Launch(const std::string& mode, const std::string& command = process::current_executable_path()) {
        options.name = "demo";
        options.secrets = {{"DEMO_PASSWORD", kPassword}};
        options.files = {{"config", ".conf", [](const auto& secrets) { return "password = " + secrets.at("DEMO_PASSWORD"); }}};
        options.command = command;
        options.args = [](const auto&) { return std::vector<std::string>{}; };
        options.extra_env = [](const auto& paths) { return sl::EnvList{{"FAKE_FILE", paths.at("config")}}; };
        options.env = process::current_environment();
        options.env.emplace_back("FAKE_PROGRAM", mode);
        options.env.emplace_back("DEMO_PASSWORD", kPassword);
        options.secret_dir = dir.file("secrets");
        options.out = options.err = [this](std::string_view words) { text += words; };
    }
    [[nodiscard]] bool empty() const { return std::filesystem::is_empty(lapilli::fs::from_utf8(dir.file("secrets"))); }
};

bool has(const std::string& text, const std::string& word) { return text.find(word) != std::string::npos; }

template <typename Work>
std::string failure(Work&& work) {
    try {
        work();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "(nothing thrown)";
}

constexpr int kPort = 5999;

/** A Vault, a folder with the programs' names, and a server that remembers passwords from the verifiers it is given. */
struct Postgres {
    test::TempDir dir;
    test::FakeEnv env{{{"EXCUBITOR_PG_LOCAL_ROOT", dir.file("root")}}};
    vault::SharedVault vault{dir.file("vault")};
    std::map<std::string, std::string> verifiers;
    std::vector<pg::PsqlScript> scripts;
    bool refuse_passwords = false;
    std::optional<int> port = kPort;
    std::optional<pg::Setup> setup;

    Postgres() {
        const auto paths = pg::paths(env);
        lapilli::fs::write_file(lapilli::fs::from_utf8(node_path::join(paths.bin_dir, "initdb.exe")), "x", true);
        pg::SetupDeps deps;
        deps.vault = &vault;
        deps.port = [this] { return port; };
        deps.now_ms = [] { return 1000LL; };
        deps.env = &env;
        deps.initdb = [this](const pg::RunnerContext&, const std::string& data_dir, const std::string& password) {
            LAPILLI_CHECK_EQ(value("PG_LOCAL_POSTGRES_PASSWORD"), password);
            lapilli::fs::write_file(lapilli::fs::from_utf8(node_path::join(data_dir, "PG_VERSION")), "18\n", true);
            lapilli::fs::write_file(lapilli::fs::from_utf8(node_path::join(data_dir, "postgresql.conf")), "# defaults\n", true);
            verifiers["postgres"] = pg::scram_verifier(password);
        };
        deps.psql = [this](const pg::RunnerContext&, const pg::PsqlScript& psql) { serve(psql); };
        setup.emplace(std::move(deps));
    }
    std::string value(const std::string& name) {
        const Json values = vault.with([&name](vault::Vault& open) { return open.values_of({name}); });
        return values.contains(name) ? values[name].get<std::string>() : "";
    }
    void serve(const pg::PsqlScript& psql) {
        scripts.push_back(psql);
        if (!pg::verifier_matches(verifiers["postgres"], psql.password)) throw std::runtime_error("psql failed (exit 2): password authentication failed");
        if (!psql.single_transaction) return;
        if (refuse_passwords) throw std::runtime_error("psql failed (exit 3): SQLSTATE 42704");
        static const std::regex kAlter("ALTER ROLE (\\w+) PASSWORD '([^']+)'");
        for (std::sregex_iterator found(psql.script.begin(), psql.script.end(), kAlter), end; found != end; ++found) verifiers[(*found)[1]] = (*found)[2];
    }
    bool accepts(const std::string& role, const std::string& password) { return pg::verifier_matches(verifiers[role], password); }
};

} // namespace

LAPILLI_TEST("a redactor finds secrets in text, also when they come in pieces") {
    const sl::Redactor redactor({"secret-one", "secret-one-longer", ""});
    LAPILLI_CHECK_EQ(redactor.redact("a secret-one-longer b secret-one"), "a [REDACTED] b [REDACTED]");
    sl::Redactor::Stream stream(redactor);
    std::string shown = stream.take("before secr");
    LAPILLI_CHECK_EQ(shown, "before ");
    shown += stream.take("et-one after\n");
    LAPILLI_CHECK_EQ(shown, "before [REDACTED] after\n");
    LAPILLI_CHECK_EQ(stream.take("nothing to wait for"), "nothing to wait for");
    LAPILLI_CHECK_EQ(stream.end(), "");
}

LAPILLI_TEST("secret files are swept by name only and go away for good") {
    test::TempDir dir;
    LAPILLI_CHECK(sl::is_secret_file_name("secret-0123456789abcdef.conf"));
    for (const char* other : {"secret-0123.conf", "secret-0123456789abcdef.conf.bak", "notes.txt", "x-secret-0123456789abcdef"}) LAPILLI_CHECK(!sl::is_secret_file_name(other));
    const std::string left = sl::write_secret_file(dir.str(), "x", ".sql");
    dir.write("notes.txt", "mine");
    LAPILLI_CHECK_EQ(sl::sweep_leftovers(dir.str()).removed, 1);
    LAPILLI_CHECK(!std::filesystem::exists(lapilli::fs::from_utf8(left)));
    LAPILLI_CHECK(std::filesystem::exists(lapilli::fs::from_utf8(dir.file("notes.txt"))));
    LAPILLI_CHECK(sl::remove_secret_file(left));
}

LAPILLI_TEST("a launch hands secrets over in a file only, hides them in the output and deletes the file") {
    Launch launch("once");
    const auto exit = sl::run_once(launch.options);
    LAPILLI_CHECK_EQ(exit.code.value_or(-1), 0);
    LAPILLI_CHECK(has(launch.text, "secret env: none"));
    LAPILLI_CHECK(has(launch.text, "file: password = [REDACTED]"));
    LAPILLI_CHECK(!has(launch.text, kPassword));
    LAPILLI_CHECK(launch.empty());
}

LAPILLI_TEST("a launch deletes the file when the program fails, is missing, or gets no secret") {
    Launch failing("fail");
    LAPILLI_CHECK_EQ(sl::run_once(failing.options).code.value_or(-1), 3);
    LAPILLI_CHECK(has(failing.text, "cannot go on"));
    LAPILLI_CHECK(failing.empty());

    Launch missing("once", "no-such-program-here.exe");
    LAPILLI_CHECK(failure([&missing] { (void)sl::run_once(missing.options); }) != "(nothing thrown)");
    LAPILLI_CHECK(missing.empty());

    Launch blank("once");
    blank.options.secrets = {{"DEMO_PASSWORD", " "}};
    LAPILLI_CHECK(has(failure([&blank] { (void)sl::run_once(blank.options); }), "DEMO_PASSWORD"));
    LAPILLI_CHECK(failure([] { sl::assert_launch_name("Bad Name"); }) != "(nothing thrown)");
}

LAPILLI_TEST("a launch gives a program its input and takes its output as it is") {
    Launch launch("copy");
    std::string got;
    int pieces = 0;
    sl::OnceOptions once;
    once.input = [&pieces] { return ++pieces <= 3 ? kPassword + std::string("\0\r\n", 3) : std::string(); };
    once.raw_output = [&got](std::string_view bytes) { got += bytes; };
    LAPILLI_CHECK_EQ(sl::run_once(launch.options, once).code.value_or(-1), 0);
    LAPILLI_CHECK_EQ(got.size(), 3 * (kPassword.size() + 3));
    LAPILLI_CHECK(launch.empty());

    Launch broken("copy");
    once.input = []() -> std::string { throw std::runtime_error("the source ended early"); };
    LAPILLI_CHECK(sl::run_once(broken.options, once).code != 0);
    LAPILLI_CHECK(broken.empty());
}

LAPILLI_TEST("a service goes on without its secret file, and never starts when it does not get ready") {
    Launch launch("stay");
    sl::ServiceOptions ready;
    ready.ready = [&launch] { return has(launch.text, "file: "); };
    ready.ask_every = std::chrono::milliseconds(20);
    const auto service = sl::start_service(launch.options, ready);
    LAPILLI_CHECK(launch.empty());
    LAPILLI_CHECK(!service->wait(std::chrono::milliseconds(10)));
    service->stop();
    LAPILLI_CHECK(service->wait(std::chrono::seconds(20)).has_value());

    Launch never("stay");
    sl::ServiceOptions impatient;
    impatient.ready = [] { return false; };
    impatient.ready_timeout = std::chrono::milliseconds(100);
    impatient.ask_every = std::chrono::milliseconds(20);
    LAPILLI_CHECK(failure([&] { (void)sl::start_service(never.options, impatient); }) != "(nothing thrown)");
    LAPILLI_CHECK(never.empty());

    Launch ended("fail");
    impatient.ready_timeout = std::chrono::seconds(30);
    LAPILLI_CHECK(has(failure([&] { (void)sl::start_service(ended.options, impatient); }), "3"));
    LAPILLI_CHECK(ended.empty());
}

LAPILLI_TEST("credentials: the server's verifier, addresses and the password file") {
    pg::ScramOptions fixed;
    fixed.salt = std::string(16, '\x07');
    LAPILLI_CHECK_EQ(pg::scram_verifier(std::string(20, 'a'), fixed),
                     "SCRAM-SHA-256$4096:BwcHBwcHBwcHBwcHBwcHBw==$EshJJ8b4JdEE4CHDVX4v3c7S+e75nWLMSbsbGZyd0ag=:l7xKfo62lwYcVBCw78VCU8SGUUcJO7NCcf5XuKDNPW4=");
    const std::string password = pg::generate_password();
    LAPILLI_CHECK_EQ(password.size(), 43u);
    LAPILLI_CHECK(pg::verifier_matches(pg::scram_verifier(password), password));
    LAPILLI_CHECK(!pg::verifier_matches(pg::scram_verifier(password), password + "x"));
    LAPILLI_CHECK(!pg::verifier_matches("", password));
    LAPILLI_CHECK(failure([] { (void)pg::scram_verifier("short"); }) != "(nothing thrown)");
    LAPILLI_CHECK(failure([] { (void)pg::scram_verifier("has space but long enough"); }) != "(nothing thrown)");
    LAPILLI_CHECK_EQ(pg::database_url("a", "p@s:s", 5432, "db"), "postgres://a:p%40s%3As@127.0.0.1:5432/db");
    LAPILLI_CHECK_EQ(pg::kvs_url("a", "b", 6379), "redis://a:b@127.0.0.1:6379");
    LAPILLI_CHECK_EQ(pg::pgpass_line("a", "p:w\\d", 5432), "127.0.0.1:5432:*:a:p\\:w\\\\d\n");
}

LAPILLI_TEST("the settings keep to this machine and keep statements out of the log") {
    test::TempDir dir;
    dir.write("data/postgresql.conf", "# defaults\n");
    pg::write_cluster_config(dir.file("data"), kPort);
    pg::write_cluster_config(dir.file("data"), kPort);
    const auto read = [&dir](const std::string& name) { return lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(dir.file("data/" + name)), 65536); };
    LAPILLI_CHECK_EQ(read("postgresql.conf"), "# defaults\n\ninclude = 'ludiars.conf'\n");
    const std::string conf = read("ludiars.conf");
    for (const char* line : {"listen_addresses = '127.0.0.1'\n", "port = 5999\n", "log_statement = 'none'\n", "log_min_error_statement = 'panic'\n", "log_min_messages = 'log'\n", "wal_recycle = off\n"}) {
        LAPILLI_CHECK(has(conf, line));
    }
    LAPILLI_CHECK(!has(conf, "fsync"));
    pg::write_test_cluster_config(dir.file("data"), kPort);
    LAPILLI_CHECK(has(read("ludiars.conf"), "fsync = off\n"));
    LAPILLI_CHECK(!has(read("pg_hba.conf"), "trust"));
    LAPILLI_CHECK(failure([] { (void)pg::server_settings(0); }) != "(nothing thrown)");
    dir.write("other/file", "x");
    LAPILLI_CHECK(failure([&dir] { pg::assert_empty_or_missing(dir.file("other")); }) != "(nothing thrown)");
    LAPILLI_CHECK(!pg::has_cluster(dir.file("other")));
}

LAPILLI_TEST("psql's failures are told by their state only, and programs get no environment beyond what they need") {
    LAPILLI_CHECK_EQ(pg::sqlstate_only("psql:x.sql:1: ERROR:  42704\nERROR:  42704\nERROR:  28P01"), "SQLSTATE 42704, 28P01");
    LAPILLI_CHECK_EQ(pg::sqlstate_only("FATAL:  password authentication failed for user \"x\""), "password authentication failed");
    LAPILLI_CHECK_EQ(pg::sqlstate_only("connection to server failed: Connection refused"), "could not connect");
    LAPILLI_CHECK_EQ(pg::sqlstate_only("SELECT 'a secret'"), "see psql exit code");
    const test::FakeEnv env({{"PATH", "p"}, {"EXCUBITOR_SERVICE_TOKEN", "t"}, {"HOME", "h"}});
    LAPILLI_CHECK(pg::program_env(env) == (lapilli::process::EnvList{{"PATH", "p"}, {"HOME", "h"}}));
}

LAPILLI_TEST("the Windows service: its state, who may control it, and the administrator's steps") {
    LAPILLI_CHECK_EQ(pg::parse_service_state("SERVICE_NAME: x\r\n        STATE              : 4  RUNNING\r\n"), "running");
    LAPILLI_CHECK_EQ(pg::parse_service_state("        STATE              : 1  STOPPED\n"), "stopped");
    LAPILLI_CHECK_EQ(pg::parse_service_state("nothing"), "");
    const std::string sddl = "D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)S:(AU;FA;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;WD)";
    const std::string granted = pg::grant_service_control(sddl, "S-1-5-21-1-2-3-1001");
    LAPILLI_CHECK_EQ(granted, "D:(A;;CCLCSWRPWPDTLOCRRC;;;SY)(A;;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;BA)(A;;LCRPWPLORC;;;S-1-5-21-1-2-3-1001)S:(AU;FA;CCDCLCSWRPWPDTLOCRSDRCWDWO;;;WD)");
    LAPILLI_CHECK_EQ(pg::grant_service_control(granted, "S-1-5-21-1-2-3-1001"), granted);
    LAPILLI_CHECK(failure([&sddl] { (void)pg::grant_service_control(sddl, "Everyone"); }) != "(nothing thrown)");

    pg::ProvisionInput input;
    input.pg_ctl = "C:\\pg\\pg_ctl.exe";
    input.install_root = "C:\\root\\bin";
    input.data_dir = "C:\\root\\data";
    input.worker_sid = "S-1-5-21-1-2-3-1001";
    const auto plan = pg::provision_plan(input);
    LAPILLI_CHECK(plan.front().args == (std::vector<std::string>{"register", "-N", "ludiars-pg-local", "-U", "NT SERVICE\\ludiars-pg-local", "-D", "C:\\root\\data", "-S", "demand"}));
    std::string all;
    for (const auto& step : plan) all += lapilli::text::js_join(step.args, " ") + "\n";
    LAPILLI_CHECK(has(all, "C:\\root\\data /inheritance:r /grant:r NT SERVICE\\ludiars-pg-local:(OI)(CI)F *S-1-5-18:(OI)(CI)F *S-1-5-32-544:(OI)(CI)F"));
    LAPILLI_CHECK(has(all, "C:\\root\\data /remove:g *S-1-5-21-1-2-3-1001"));
    LAPILLI_CHECK(has(all, "C:\\root\\data /setowner *S-1-5-32-544"));
    LAPILLI_CHECK_EQ(plan.back().command, "sdset");
    input.service_exists = true;
    LAPILLI_CHECK_EQ(pg::provision_plan(input).front().command, "icacls.exe");
}

LAPILLI_TEST("an archive is taken apart only after its digest was checked, and once") {
    test::TempDir dir;
    pg::PinnedArchive archive{"demo-1", "1", "demo.zip", "https://example.invalid/demo.zip", lapilli::crypto::sha256_hex("the archive"), {"bin"}, {"bin/program.exe"}, ".installed.json"};
    std::vector<std::string> steps;
    std::string sent = "something else";
    pg::InstallDeps deps;
    deps.download = [&](const std::string&, const std::string& file) {
        steps.emplace_back("download");
        lapilli::fs::write_file(lapilli::fs::from_utf8(file), sent);
    };
    deps.extract = [&steps](const std::string&, const std::string& into, const std::vector<std::string>&) {
        steps.emplace_back("extract");
        lapilli::fs::write_file(lapilli::fs::from_utf8(node_path::join(into, "bin/program.exe")), "x", true);
    };
    const std::string target = dir.file("bin/demo-1");
    LAPILLI_CHECK(failure([&] { (void)pg::ensure_installed(target, archive, deps); }) != "(nothing thrown)");
    LAPILLI_CHECK(!pg::is_installed(target, archive));
    LAPILLI_CHECK(steps == std::vector<std::string>{"download"});
    LAPILLI_CHECK(std::filesystem::is_empty(lapilli::fs::from_utf8(dir.file("bin"))));
    sent = "the archive";
    LAPILLI_CHECK(pg::ensure_installed(target, archive, deps));
    LAPILLI_CHECK(!pg::ensure_installed(target, archive, deps));
    LAPILLI_CHECK_EQ(steps.size(), 3u);
    archive.version = "2";
    LAPILLI_CHECK(!pg::is_installed(target, archive));
    for (const auto* release : {&pg::postgres_release(), &pg::garnet_release(), &pg::dotnet_release()}) {
        LAPILLI_CHECK(release->url.starts_with("https://"));
        LAPILLI_CHECK_EQ(release->sha256.size(), 64u);
    }
}

LAPILLI_TEST("pg-local: the superuser's password is in the Vault before the cluster is made") {
    Postgres db;
    LAPILLI_CHECK_EQ(db.setup->initialize().dump(), R"({"status":"initialized"})");
    LAPILLI_CHECK_EQ(db.setup->initialize().dump(), R"({"status":"configured"})");
    LAPILLI_CHECK_EQ(db.setup->status()["cluster"].dump(), "true");
    db.port = std::nullopt;
    LAPILLI_CHECK(failure([&db] { (void)db.setup->initialize(); }) != "(nothing thrown)");
}

LAPILLI_TEST("pg-local: passwords, addresses and bindings are made once and changed on request") {
    Postgres db;
    LAPILLI_CHECK(has(failure([&db] { (void)db.setup->apply_roles({}); }), "run initialize first"));
    (void)db.setup->initialize();
    const Json first = db.setup->apply_roles({});
    LAPILLI_CHECK_EQ(first["passwords_set"].size(), pg::roles().size() - 1);
    for (const auto& role : pg::roles()) LAPILLI_CHECK(db.accepts(role.name, db.value(role.password_entry)));
    LAPILLI_CHECK_EQ(db.setup->apply_roles({}).dump(), R"({"passwords_set":[],"restart":[]})");
    for (const auto& psql : db.scripts) LAPILLI_CHECK(!has(psql.script, db.value("PG_LOCAL_CONCORDIA_APP_PASSWORD")));

    const std::string before = db.value("PG_LOCAL_CONCORDIA_APP_PASSWORD");
    db.refuse_passwords = true;
    LAPILLI_CHECK(has(failure([&db] { (void)db.setup->apply_roles({"concordia_app"}); }), "SQLSTATE 42704"));
    LAPILLI_CHECK_EQ(db.value("PG_LOCAL_CONCORDIA_APP_PASSWORD"), before);
    LAPILLI_CHECK_EQ(db.value("PG_LOCAL_CONCORDIA_APP_PASSWORD_PENDING"), "");
    db.refuse_passwords = false;
    LAPILLI_CHECK_EQ(db.setup->apply_roles({"concordia_app", "postgres"})["restart"].dump(), R"(["concordia"])");
    LAPILLI_CHECK(db.value("PG_LOCAL_CONCORDIA_APP_PASSWORD") != before);
    LAPILLI_CHECK(has(db.value("CONCORDIA_DATABASE_URL"), db.value("PG_LOCAL_CONCORDIA_APP_PASSWORD")));
    LAPILLI_CHECK(failure([&db] { (void)db.setup->apply_roles({"nobody"}); }) != "(nothing thrown)");
}

LAPILLI_TEST("pg-local: a rotation that stopped halfway is finished by the next one") {
    Postgres db;
    (void)db.setup->initialize();
    (void)db.setup->apply_roles({});
    const std::string waiting = pg::generate_password();
    db.vault.with([&waiting](vault::Vault& open) { open.set_entry("PG_LOCAL_POSTGRES_PASSWORD_PENDING", waiting, "secret", 1); });
    db.verifiers["postgres"] = pg::scram_verifier(waiting);
    (void)db.setup->apply_roles({});
    LAPILLI_CHECK_EQ(db.value("PG_LOCAL_POSTGRES_PASSWORD"), waiting);
    LAPILLI_CHECK_EQ(db.value("PG_LOCAL_POSTGRES_PASSWORD_PENDING"), "");
}

LAPILLI_TEST("Garnet: exactly its users, by hash, from this machine and memory only") {
    const std::string hashes = garnet::hashes_json(garnet::app(), {{"concordia", "one"}, {"revisor", "two"}});
    const std::string acl = garnet::render_acl(garnet::app(), hashes);
    LAPILLI_CHECK(acl.starts_with("user default off\n"));
    LAPILLI_CHECK(has(acl, "user concordia on #" + lapilli::crypto::sha256_hex("one") + " "));
    LAPILLI_CHECK(!has(acl, "one "));
    for (const char* wrong : {"", "{}", "[]", R"({"concordia":"x","revisor":"y"})", R"({"concordia":"x on ~* +@all\nuser more"})"}) {
        LAPILLI_CHECK(failure([&wrong] { (void)garnet::render_acl(garnet::app(), wrong); }) != "(nothing thrown)");
    }
    LAPILLI_CHECK(failure([] { (void)garnet::hashes_json(garnet::app(), {{"concordia", "one"}}); }) != "(nothing thrown)");
    const std::string args = lapilli::text::js_join(garnet::server_args(6379, "acl", "work"), " ");
    LAPILLI_CHECK(args.starts_with("--bind 127.0.0.1 --port 6379 "));
    for (const char* never : {"--aof", "--recover", "--lua", "--storage-tier"}) LAPILLI_CHECK(!has(args, never));
    const std::string program = node_path::resolve("garnet/GarnetServer.exe");
    LAPILLI_CHECK(garnet::is_orphan({1, program, "GarnetServer.exe --bind 127.0.0.1 --port 6379"}, program, 6379));
    LAPILLI_CHECK(!garnet::is_orphan({1, program, "GarnetServer.exe --port 63790"}, program, 6379));
    LAPILLI_CHECK(!garnet::is_orphan({1, node_path::resolve("else/GarnetServer.exe"), "GarnetServer.exe --port 6379"}, program, 6379));
}

LAPILLI_TEST("pg-test: a role that makes databases and nothing else, from a verifier that cannot carry SQL") {
    const std::string verifier = pg::scram_verifier(pg::generate_password());
    const std::string script = test_clusters::role_script(verifier);
    LAPILLI_CHECK(has(script, "CREATE ROLE ludiars_test LOGIN CREATEDB NOSUPERUSER NOCREATEROLE NOREPLICATION NOBYPASSRLS INHERIT PASSWORD '" + verifier + "';"));
    LAPILLI_CHECK(has(script, "REVOKE CONNECT, TEMPORARY ON DATABASE template1 FROM PUBLIC;"));
    for (const std::string& wrong : {std::string(), verifier + "'; DROP ROLE postgres; --", verifier + "\n", std::string("plain-password-0123")}) {
        const std::string said = failure([&wrong] { (void)test_clusters::role_script(wrong); });
        LAPILLI_CHECK(has(said, "PG_TEST_ROLE_VERIFIER"));
        LAPILLI_CHECK(!has(said, "DROP"));
    }
}

LAPILLI_TEST("the routes: names only, checked bodies, one operation at a time") {
    test::TempDir dir;
    vault::SharedVault vault{dir.file("vault")};
    std::vector<std::string> logs;
    backend::ClusterRoutesDeps deps;
    deps.vault = &vault;
    deps.port = [](const std::string&) { return std::optional<int>(kPort); };
    deps.now_ms = [] { return 1LL; };
    deps.log = [&logs](const std::string& name, int level, const std::string& message, const Json& fields) { logs.push_back(name + " " + std::to_string(level) + " " + message + " " + fields.dump()); };
    backend::ApiRouter router{backend::ApiRouterOptions{{}, {}, [](int, const std::string&, const Json&) {}, [] { return std::string("id"); }, [] { return 0LL; }}};
    backend::add_cluster_routes(router, deps);
    const auto ask = [&router](const std::string& method, const std::string& path, const std::string& body) {
        backend::LocalRequest request;
        request.method = method;
        request.path = path;
        request.target = path;
        request.body = body;
        request.remote_address = "127.0.0.1";
        request.headers = {{"host", "127.0.0.1:17332"}, {"content-type", "application/json"}};
        const auto answer = router.handle(request);
        return answer ? std::to_string(answer->status) + " " + answer->body : std::string("none");
    };
    LAPILLI_CHECK_EQ(ask("POST", "/api/v1/garnet-app/users", R"({"rotate":["nobody"]})"), R"(400 {"error":"invalid_body"})");
    LAPILLI_CHECK_EQ(ask("POST", "/api/v1/garnet-app/users", R"({"more":1})"), R"(400 {"error":"invalid_body"})");
    LAPILLI_CHECK_EQ(ask("POST", "/api/v1/garnet-app/users", ""), R"(200 {"passwords_set":["concordia","revisor"],"restart":["garnet-app","concordia","revisor"]})");
    LAPILLI_CHECK_EQ(ask("POST", "/api/v1/test-clusters/credentials", "{}"), R"(200 {"passwords_set":["pg-test","garnet-test"],"restart":["pg-test","garnet-test","revisor"]})");
    LAPILLI_CHECK_EQ(ask("POST", "/api/v1/test-clusters/credentials", "{}"), R"(200 {"passwords_set":[],"restart":[]})");
    const std::string status = ask("GET", "/api/v1/test-clusters", "");
    LAPILLI_CHECK(has(status, R"({"name":"PG_TEST_ROLE_VERIFIER","set":true})"));
    LAPILLI_CHECK(!has(status, "SCRAM"));
    LAPILLI_CHECK_EQ(logs.size(), 3u);

    backend::OneAtATime turn("demo", [](const std::string&, int, const std::string&, const Json&) {});
    std::string second;
    const auto answer = turn.run("first", [&] {
        std::thread([&] { second = turn.run("second", [] { return Json("x"); }).body; }).join();
        return Json("done");
    });
    LAPILLI_CHECK_EQ(answer.body, R"("done")");
    LAPILLI_CHECK_EQ(second, R"({"error":"busy","message":"another demo operation is running"})");
}
