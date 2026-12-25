// Domain: pg-backup
// Stage 6f: pg-local's backups (src/pg-backup/pg-backup.test.ts), against a made-up server. With a real PostgreSQL and against the Node
// version: tests/parity/pg-backup-parity.mjs.
#include "backend/cluster_routes.hpp"
#include "common/node_path.hpp"
#include "common/number_text.hpp"
#include "local_postgres/roles.hpp"
#include "pg_backup/admin.hpp"
#include "pg_backup/format.hpp"
#include "pg_backup/job.hpp"
#include "pg_backup/policy.hpp"
#include "support/test_support.hpp"
#include "vault/vault_doc.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>
#include <lapilli/text.hpp>

#include <ctime>
#include <filesystem>
#include <map>
#include <regex>
#include <set>
#include <string>

using namespace excubitor;
using namespace excubitor::pg_backup;
using lapilli::Json;

namespace {

constexpr long long kDay = 24LL * 60 * 60 * 1000;

template <typename Work>
std::string failure(Work&& work) {
    try {
        work();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "(nothing thrown)";
}

bool has(const std::string& text, const std::string& word) { return text.find(word) != std::string::npos; }

/** A local time, wherever this runs. */
long long local(int day, int hour, int minute) {
    std::tm parts{};
    parts.tm_year = 126;
    parts.tm_mon = 11;
    parts.tm_mday = day;
    parts.tm_hour = hour;
    parts.tm_min = minute;
    parts.tm_isdst = -1;
    return static_cast<long long>(std::mktime(&parts)) * 1000;
}

using Tables = std::map<std::string, long long>;

/** pg-local as pg-backup sees it: databases with their tables' row counts. */
struct FakeServer {
    std::map<std::string, Tables> databases{{"postgres", {}}, {"concordia", {{"chat_messages", 25}, {"transcript_logs", 40}}}, {"revisor", {{"jobs", 7}}}};
    std::set<std::string> connected;
    std::vector<std::string> statements;
    bool up = true;
    /** The connection breaks at the statement that has this in it. */
    std::string breaks_at;
    bool dump_fails = false;
    bool restore_loses_a_row = false;

    std::vector<Row> answer(const std::string& database, const std::string& sql, const std::vector<std::string>& parameters) {
        std::smatch found;
        const auto match = [&](const char* pattern) { return std::regex_match(sql, found, std::regex(pattern)); };
        std::vector<Row> rows;
        if (has(sql, "pg_export_snapshot")) return {{"00000003-0000001B-1"}};
        if (has(sql, "pg_inherits")) {
            for (const auto& [name, unused] : databases.at(database)) rows.push_back({"public", name, has("," + parameters.at(0).substr(1, parameters.at(0).size() - 2) + ",", "," + name + ",") ? "t" : "f"});
            return rows;
        }
        if (match("SELECT count.* FROM ONLY \"public\"\\.\"(.*)\"")) return {{std::to_string(databases.at(database).at(found[1]))}};
        if (sql == "SELECT datname FROM pg_database") {
            for (const auto& [name, unused] : databases) rows.push_back({name});
            return rows;
        }
        if (has(sql, "pg_stat_activity")) {
            for (const auto& name : connected) rows.push_back({name});
            return rows;
        }
        if (has(sql, "SELECT 1 FROM pg_database")) return databases.contains(parameters.at(0)) ? std::vector<Row>{{"1"}} : std::vector<Row>{};
        if (!breaks_at.empty() && has(sql, breaks_at)) throw std::runtime_error("the connection broke");
        statements.push_back(sql);
        if (match("CREATE DATABASE (\\w+) .*")) databases[found[1]] = {};
        if (match("DROP DATABASE IF EXISTS (\\w+) .*")) databases.erase(found[1].str());
        if (match("ALTER DATABASE (\\w+) RENAME TO (\\w+)")) {
            databases[found[2]] = databases.at(found[1]);
            databases.erase(found[1].str());
        }
        return {};
    }
    struct FakeClient final : Client {
        FakeServer& server;
        std::string database;
        FakeClient(FakeServer& of, std::string name) : server(of), database(std::move(name)) {}
        std::vector<Row> query(const std::string& sql, const std::vector<std::string>& parameters) override { return server.answer(database, sql, parameters); }
    };
    Tools tools() {
        Tools tools;
        tools.connect = [this](const Connection& to) -> std::unique_ptr<Client> {
            if (!up || !databases.contains(to.database)) throw std::runtime_error("could not connect");
            return std::make_unique<FakeClient>(*this, to.database);
        };
        tools.dump = [this](const DumpRequest& request) {
            for (const auto& [name, rows] : databases.at(request.database)) {
                const bool excluded = std::find(request.excluded.begin(), request.excluded.end(), name) != request.excluded.end();
                request.output(name + "=" + std::to_string(excluded ? 0 : rows) + ";");
            }
            if (dump_fails) throw std::runtime_error("pg_dump failed (exit 1): SQLSTATE 57014\nmore");
        };
        tools.restore = [this](const RestoreRequest& request) {
            std::string dump;
            for (std::string piece = request.input(); !piece.empty(); piece = request.input()) dump += piece;
            for (const auto& item : lapilli::text::split(dump, ';')) {
                if (item.empty()) continue;
                const auto at = item.find('=');
                databases[request.database][item.substr(0, at)] = require_integer<long long>(item.substr(at + 1)) - (restore_loses_a_row && item.starts_with("chat") ? 1 : 0);
            }
        };
        return tools;
    }
};

struct Fixture {
    test::TempDir dir;
    test::FakeEnv env{{{"EXCUBITOR_PG_BACKUP_ROOT", dir.file("backup")}, {"EXCUBITOR_PG_LOCAL_ROOT", dir.file("pg")}}};
    vault::SharedVault vault{dir.file("vault")};
    FakeServer server;
    long long now = local(10, 12, 0);
    Json job_env = Json::object();
    Paths folders = paths(env);
    std::vector<std::string> lines;
    std::optional<Admin> admin;

    Fixture() {
        AdminDeps deps;
        deps.vault = &vault;
        deps.port = [] { return std::optional<int>(5432); };
        deps.job_env = [this] { return job_env; };
        deps.now_ms = [this] { return now; };
        deps.paths = folders;
        deps.tools = server.tools();
        admin.emplace(std::move(deps));
        set("PG_LOCAL_POSTGRES_PASSWORD", "superuser-password");
        set(kReaderUrlEntry, "postgres://backup_reader:reader-password@127.0.0.1:5432/postgres");
    }
    void set(const std::string& name, const std::string& value) {
        vault.with([&](vault::Vault& open) { open.set_entry(name, value, "secret", 1); });
    }
    std::string value(const std::string& name) {
        const Json values = vault.with([&name](vault::Vault& open) { return open.values_of({name}); });
        return values.contains(name) ? values[name].get<std::string>() : "";
    }
    BackupResult back_up() {
        BackupOptions options;
        options.paths = folders;
        options.password = "reader-password";
        options.port = 5432;
        options.key = parse_key(value(kKeyEntry));
        options.retention_days = 3;
        options.now_ms = [this] { return now; };
        return take_backup(server.tools(), options);
    }
    [[nodiscard]] std::string generation(const std::string& stamp, const std::string& name) const { return node_path::join(folders.generations_dir, stamp + "/" + name); }
    Job job() {
        JobDeps deps;
        deps.settings.retention_days = 3;
        deps.settings.minute = 210;
        deps.settings.key = std::string(32, 'k');
        deps.settings.reader_password = "x";
        deps.settings.reader_port = 5432;
        deps.paths = folders;
        deps.tools = server.tools();
        deps.now_ms = [this] { return now; };
        deps.log = [this](const std::string& line) { lines.push_back(line); };
        return Job(std::move(deps));
    }
};

std::string open_all(const std::string& file, const std::string& key, std::size_t piece) {
    Opener opener({key});
    std::string plain;
    for (std::size_t at = 0; at < file.size(); at += piece) plain += opener.add(std::string_view(file).substr(at, piece));
    opener.finish();
    return plain;
}

} // namespace

LAPILLI_TEST("the file: what Node wrote opens, and so does what is written here, in pieces of any size") {
    const std::string key = parse_key("BwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwcHBwc");
    LAPILLI_CHECK_EQ(key_id(key), "9f74fcdbbf1c1795");
    const std::string of_node = lapilli::crypto::base64_decode("TERQR0JLMDGfdPzbvxwXleZJHSsaucEAAAAACAAAAAAAAAAIVWOjWQJltEM8PezDLHJ4ib9BBGzlipbFAAAACC4vt67kxn1SmsjQmU90rjMejDbWD5nIwQAAAATwzHTj2grGoFNyMVCW0+1lb6oHOQ==").value();
    for (const std::size_t piece : {1u, 7u, 1000u}) LAPILLI_CHECK_EQ(open_all(of_node, key, piece), "twenty bytes of text");

    for (const std::size_t length : {0u, 1u, 16u, 17u, 1000u}) {
        const std::string plain(length, 'p');
        Sealer sealer(key, 16);
        std::string file;
        for (std::size_t at = 0; at < length; at += 5) file += sealer.add(std::string_view(plain).substr(at, 5));
        file += sealer.finish();
        LAPILLI_CHECK_EQ(open_all(file, key, 13), plain);
        LAPILLI_CHECK_EQ(file.size(), 32 + length + 20 * std::max<std::size_t>(1, (length + 15) / 16));
    }
}

LAPILLI_TEST("the file: a changed, missing, moved, added or cut piece is refused") {
    const std::string key(32, 'k');
    Sealer sealer(key, 16);
    std::string file = sealer.add(std::string(48, 'x') + "end");
    file += sealer.finish();
    const std::size_t chunk = 36;
    const auto refused = [&key](const std::string& bytes) { return failure([&] { (void)open_all(bytes, key, 11); }); };
    std::string changed = file;
    changed[40] ^= 1;
    LAPILLI_CHECK_EQ(refused(changed), "the backup file failed authentication (damaged, altered or reordered)");
    LAPILLI_CHECK(has(refused(file.substr(0, 32) + file.substr(32 + chunk)), "failed authentication"));
    LAPILLI_CHECK(has(refused(file.substr(0, 32) + file.substr(32 + chunk, chunk) + file.substr(32, chunk) + file.substr(32 + 2 * chunk)), "failed authentication"));
    LAPILLI_CHECK_EQ(refused(file.substr(0, 32 + 3 * chunk)), "the backup file is truncated");
    LAPILLI_CHECK_EQ(refused(file.substr(0, file.size() - 1)), "the backup file is truncated");
    LAPILLI_CHECK(refused(file + "x") != "(nothing thrown)");
    LAPILLI_CHECK_EQ(refused(""), "not a pg-backup file");
    LAPILLI_CHECK_EQ(refused(std::string(64, 'x')), "not a pg-backup file");
    LAPILLI_CHECK(has(failure([&file] { (void)open_all(file, std::string(32, 'o'), 100); }), "no key in Vault matches"));
}

LAPILLI_TEST("the key is 32 bytes and is never quoted") {
    LAPILLI_CHECK_EQ(parse_key(generate_key()).size(), 32u);
    for (const std::string& wrong : {std::string(), std::string("short"), generate_key() + "=", "*" + generate_key().substr(1)}) {
        LAPILLI_CHECK_EQ(failure([&wrong] { (void)parse_key(wrong); }), "the backup encryption key is missing or malformed");
    }
}

LAPILLI_TEST("a generation may not outlive the data in it") {
    const test::FakeEnv none;
    LAPILLI_CHECK_EQ(retention_days(none), 3);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(check_retention(3, none)["shortest"]),
                     R"json({"database":"concordia","what":"message bodies (chat_messages, delegation prompts, subsidiary requests, ...)","days":30})json");
    LAPILLI_CHECK(retention_violations(30, none).empty());
    LAPILLI_CHECK(!retention_violations(31, none).empty());
    const test::FakeEnv shorter({{"CONCORDIA_PURGE_AFTER_DAYS", "2"}});
    LAPILLI_CHECK_EQ(retention_violations(3, shorter).size(), 1u);
    LAPILLI_CHECK_EQ(find_database("concordia").excluded.size(), 5u);

    test::FakeEnv env({{kKeyEntry, generate_key()}, {kReaderUrlEntry, "postgres://backup_reader:a%2Fb@127.0.0.1:5432/postgres"}});
    LAPILLI_CHECK_EQ(job_settings(env).reader_password, "a/b");
    LAPILLI_CHECK_EQ(job_settings(env).minute, 210);
    env.set("PG_BACKUP_AT", "02:59");
    LAPILLI_CHECK(has(failure([&env] { (void)job_settings(env); }), "sweep window"));
    env.set("PG_BACKUP_AT", "03:00");
    env.set("PG_BACKUP_RETENTION_DAYS", "31");
    LAPILLI_CHECK(has(failure([&env] { (void)job_settings(env); }), "is longer than the retention"));
    for (const char* wrong : {"", "x", "http://backup_reader:p@127.0.0.1:5/", "postgres://postgres:p@127.0.0.1:5/", "postgres://backup_reader:hidden@10.0.0.1:5/", "postgres://backup_reader:p@127.0.0.1/", "postgres://backup_reader@127.0.0.1:5/"}) {
        const std::string said = failure([&wrong] { (void)parse_reader_url(wrong); });
        LAPILLI_CHECK(has(said, kReaderUrlEntry));
        LAPILLI_CHECK(!has(said, "hidden"));
    }
}

LAPILLI_TEST("the programs' arguments hold no password, and a connection's error only its state") {
    const std::string dump = lapilli::text::js_join(dump_args(5432, "concordia", "00000003-0000001B-1", {"rules_log"}), " ");
    LAPILLI_CHECK_EQ(dump, "-h 127.0.0.1 -p 5432 -U backup_reader -d concordia -w --format=custom --snapshot=00000003-0000001B-1 --lock-wait-timeout=10min --exclude-table-data-and-children=*.rules_log");
    LAPILLI_CHECK(has(lapilli::text::js_join(restore_args(5432, "x_restore_1", "concordia_app"), " "), "--no-owner --role=concordia_app --exit-on-error --single-transaction"));
    LAPILLI_CHECK(failure([] { (void)dump_args(1, "concordia", "x; y", {}); }) != "(nothing thrown)");
    LAPILLI_CHECK(failure([] { (void)restore_args(1, "a b", "c"); }) != "(nothing thrown)");
    LAPILLI_CHECK_EQ(safe_connect_error("connection to server failed: FATAL:  28P01: password authentication failed for user \"x\""), "password authentication failed");
    LAPILLI_CHECK_EQ(safe_connect_error("FATAL:  3D000: database \"secret\" does not exist"), "SQLSTATE 3D000");
    LAPILLI_CHECK_EQ(safe_connect_error("connection refused"), "could not connect");
    LAPILLI_CHECK_EQ(quote_qualified("a\"b", "c"), "\"a\"\"b\".\"c\"");
}

LAPILLI_TEST("names and times") {
    const long long at = parse_stamp("20261209T183000Z").value();
    LAPILLI_CHECK_EQ(stamp_of(at), "20261209T183000Z");
    LAPILLI_CHECK_EQ(restored_name("concordia", "drill", at), "concordia_drill_20261209183000");
    for (const char* wrong : {"", "notes", "20269999T000000Z", "20261209T183000Z.partial"}) LAPILLI_CHECK(!parse_stamp(wrong));

    LAPILLI_CHECK_EQ(latest_slot(local(10, 12, 0), 210), local(10, 3, 30));
    LAPILLI_CHECK_EQ(latest_slot(local(10, 3, 0), 210), local(9, 3, 30));
    LAPILLI_CHECK(backup_due(local(10, 12, 0), 210, std::nullopt));
    LAPILLI_CHECK(backup_due(local(10, 12, 0), 210, local(10, 3, 29)));
    LAPILLI_CHECK(!backup_due(local(10, 12, 0), 210, local(10, 3, 30)));
    LAPILLI_CHECK(!backup_due(local(10, 1, 0), 210, std::nullopt));
    LAPILLI_CHECK(!backup_due(local(10, 2, 59), 210, std::nullopt));
    LAPILLI_CHECK(backup_due(local(10, 3, 0), 210, std::nullopt));
}

LAPILLI_TEST("a run writes sealed dumps and names and counts; one that fails leaves only why") {
    Fixture f;
    (void)f.admin->apply_key(false);
    const auto result = f.back_up();
    LAPILLI_CHECK_EQ(result.stamp, stamp_of(f.now));
    const Json manifest = read_manifest(f.folders.generations_dir, result.stamp);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(manifest["databases"][0]["tables"]), R"([{"table":"public.chat_messages","rows":25},{"table":"public.transcript_logs","rows":null}])");
    const std::string sealed = lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(f.generation(result.stamp, "concordia.dump.enc")), 4096);
    LAPILLI_CHECK(!has(sealed, "chat_messages"));
    LAPILLI_CHECK_EQ(manifest["databases"][0]["sha256"].get<std::string>(), lapilli::crypto::sha256_hex(sealed));

    f.now += 1000;
    f.server.dump_fails = true;
    LAPILLI_CHECK(has(failure([&f] { (void)f.back_up(); }), "SQLSTATE 57014"));
    const Json listed = list_generations(f.folders.generations_dir);
    LAPILLI_CHECK_EQ(listed[0]["state"].get<std::string>() + " " + listed[0]["error"].get<std::string>(), "failed pg_dump failed (exit 1): SQLSTATE 57014");
    LAPILLI_CHECK_EQ(listed[1]["state"].get<std::string>(), "complete");
    LAPILLI_CHECK(!std::filesystem::exists(lapilli::fs::from_utf8(f.generation(stamp_of(f.now), "concordia.dump.enc"))));
}

LAPILLI_TEST("one run at a time; a lock whose owner is gone or that is old is taken over") {
    test::TempDir dir;
    const std::string lock = dir.file("backup.lock");
    int runs = 0;
    with_lock(lock, 1000, [&] {
        ++runs;
        LAPILLI_CHECK_EQ(failure([&] { with_lock(lock, 1000, [&runs] { ++runs; }); }), "another backup is running");
        with_lock(lock, 1000 + 13LL * 60 * 60 * 1000, [&runs] { ++runs; });
    });
    dir.write("backup.lock", R"({"pid":999999999,"at":1000})");
    with_lock(lock, 1000, [&runs] { ++runs; });
    dir.write("backup.lock", "{");
    with_lock(lock, 1000, [&runs] { ++runs; });
    LAPILLI_CHECK_EQ(runs, 4);
    LAPILLI_CHECK(!std::filesystem::exists(lapilli::fs::from_utf8(lock)));
}

LAPILLI_TEST("the job takes the night's backup once, removes by age, and does not repeat a failure") {
    Fixture f;
    f.dir.write("backup/generations/20260101T000000Z/failed.json", "{}");
    f.dir.write("backup/generations/notes/x", "mine");
    auto job = f.job();
    job.tick();
    job.tick();
    LAPILLI_CHECK_EQ(f.lines.size(), 2u);
    LAPILLI_CHECK_EQ(f.lines[0], "removed 1 generation(s) older than 3 days");
    LAPILLI_CHECK(has(f.lines[1], "generation " + stamp_of(f.now) + ": concordia "));
    LAPILLI_CHECK(std::filesystem::exists(lapilli::fs::from_utf8(f.dir.file("backup/generations/notes/x"))));
    f.now += kDay;
    f.server.up = false;
    job.tick();
    job.tick();
    LAPILLI_CHECK_EQ(f.lines.size(), 3u);
    LAPILLI_CHECK_EQ(f.lines[2], "backup failed: could not connect");
    // Started again, it still knows of that run.
    auto again = f.job();
    again.tick();
    LAPILLI_CHECK_EQ(f.lines.size(), 3u);
}

LAPILLI_TEST("the key is made in the Vault, bound, and turned over only when nothing needs the one before") {
    Fixture f;
    const Json made = f.admin->apply_key(false);
    LAPILLI_CHECK(made["generated"].get<bool>() && made["reader_url"].get<bool>());
    const std::string first = f.value(kKeyEntry);
    LAPILLI_CHECK_EQ(made["key_id"].get<std::string>(), key_id(parse_key(first)));
    LAPILLI_CHECK_EQ(f.admin->apply_key(false)["restart"].dump(), "[]");
    const std::string stamp = f.back_up().stamp;
    LAPILLI_CHECK_EQ(f.admin->apply_key(true)["restart"].dump(), R"(["pg-backup"])");
    LAPILLI_CHECK_EQ(f.value(kPreviousKeyEntry), first);
    LAPILLI_CHECK(has(failure([&f] { (void)f.admin->apply_key(true); }), "still needed by a kept generation"));
    LAPILLI_CHECK(!f.admin->prune()["previousKeyRemoved"].get<bool>());
    LAPILLI_CHECK(f.admin->drill(stamp, "")["ok"].get<bool>());
    f.now += 4 * kDay;
    LAPILLI_CHECK_EQ(lapilli::json::stringify(f.admin->prune()), "{\"removed\":[\"" + stamp + "\"],\"failed\":[],\"droppedDatabases\":[],\"previousKeyRemoved\":true}");
    LAPILLI_CHECK(!has(lapilli::json::stringify(f.admin->status()), f.value(kKeyEntry)));
}

LAPILLI_TEST("a drill compares and leaves no database; what cannot be opened or filled leaves none either") {
    Fixture f;
    (void)f.admin->apply_key(false);
    LAPILLI_CHECK_EQ(failure([&f] { (void)f.admin->drill("", ""); }), "there is no complete generation");
    const std::string stamp = f.back_up().stamp;
    f.server.restore_loses_a_row = true;
    const Json drill = f.admin->drill("", "concordia");
    LAPILLI_CHECK_EQ(lapilli::json::stringify(drill["databases"][0]["mismatches"]), R"([{"table":"public.chat_messages","expected":25,"restored":24}])");
    LAPILLI_CHECK(!drill["ok"].get<bool>());
    LAPILLI_CHECK_EQ(lapilli::json::stringify(read_json(f.folders.drill_file)), lapilli::json::stringify(drill));
    std::filesystem::resize_file(lapilli::fs::from_utf8(f.generation(stamp, "revisor.dump.enc")), 40);
    LAPILLI_CHECK_EQ(failure([&f] { (void)f.admin->restore("revisor", ""); }), "the backup file is truncated");
    LAPILLI_CHECK_EQ(f.server.databases.size(), 3u);
}

LAPILLI_TEST("a restore goes into use only after its steps, in order, with nobody connected") {
    Fixture f;
    (void)f.admin->apply_key(false);
    (void)f.back_up();
    f.server.databases["concordia"]["chat_messages"] = 99;
    const Json restored = f.admin->restore("concordia", "");
    const std::string id = restored["id"].get<std::string>();
    LAPILLI_CHECK(restored["comparison"]["matched"].get<bool>());
    LAPILLI_CHECK_EQ(f.server.databases.at(id).at("transcript_logs"), 0);
    LAPILLI_CHECK(has(failure([&] { (void)f.admin->publish(id); }), "step retention-sweep is not done; step re-erasure is not done"));
    LAPILLI_CHECK_EQ(failure([&] { (void)f.admin->mark_step(id, "re-erasure"); }), "step retention-sweep comes first");
    LAPILLI_CHECK(has(failure([&] { (void)f.admin->mark_step(id, "x"); }), "unknown step: x (steps: retention-sweep, re-erasure)"));
    (void)f.admin->mark_step(id, "retention-sweep");
    (void)f.admin->mark_step(id, "re-erasure");
    f.server.connected = {"concordia"};
    LAPILLI_CHECK_EQ(failure([&] { (void)f.admin->publish(id); }), "stop the service first: concordia still has connections");
    f.server.connected = {};
    const std::string replaced = f.admin->publish(id)["replaced"].get<std::string>();
    LAPILLI_CHECK_EQ(f.server.databases.at("concordia").at("chat_messages"), 25);
    LAPILLI_CHECK_EQ(f.server.databases.at(replaced).at("chat_messages"), 99);
    LAPILLI_CHECK_EQ(f.server.statements.back(), "GRANT CONNECT ON DATABASE concordia TO backup_reader;");
    LAPILLI_CHECK_EQ(failure([&] { (void)f.admin->publish(id); }), "cannot publish: the restore is published");
    LAPILLI_CHECK_EQ(f.admin->discard(id).dump(), "{\"dropped\":\"" + replaced + "\"}");
    LAPILLI_CHECK_EQ(f.admin->discard(id).dump(), R"({"dropped":null})");
    LAPILLI_CHECK_EQ(failure([&] { (void)f.admin->discard("concordia_restore_20200101000000"); }), "no restore concordia_restore_20200101000000");
}

LAPILLI_TEST("a publish that broke off after the swap is finished by the next one") {
    Fixture f;
    (void)f.admin->apply_key(false);
    (void)f.back_up();
    f.server.databases.at("revisor").at("jobs") = 99;
    const std::string id = f.admin->restore("revisor", "")["id"].get<std::string>();
    (void)f.admin->mark_step(id, "retention-sweep");
    // Before the swap: nothing has changed, and it can be tried again or given up.
    f.server.breaks_at = "ALTER DATABASE";
    LAPILLI_CHECK_EQ(failure([&] { (void)f.admin->publish(id); }), "the connection broke");
    LAPILLI_CHECK_EQ(f.server.databases.at("revisor").at("jobs"), 99);
    // After it.
    f.server.breaks_at = "REVOKE CONNECT, TEMPORARY";
    LAPILLI_CHECK_EQ(failure([&] { (void)f.admin->publish(id); }), "the connection broke");
    LAPILLI_CHECK_EQ(f.server.databases.at("revisor").at("jobs"), 7);
    LAPILLI_CHECK_EQ(failure([&] { (void)f.admin->discard(id); }), "the publish of this restore was interrupted; run publish again first");
    f.server.breaks_at.clear();
    f.server.connected = {"revisor"};
    f.now += 1000;
    const std::string replaced = f.admin->publish(id)["replaced"].get<std::string>();
    LAPILLI_CHECK_EQ(f.server.databases.at(replaced).at("jobs"), 99);
    LAPILLI_CHECK_EQ(f.server.databases.at("revisor").at("jobs"), 7);
    LAPILLI_CHECK_EQ(load_record(f.folders.restores_dir, id)["state"].get<std::string>(), "published");
    LAPILLI_CHECK_EQ(f.admin->discard(id).dump(), "{\"dropped\":\"" + replaced + "\"}");
}

LAPILLI_TEST("copies of a database go by their age, and those of others stay") {
    Fixture f;
    (void)f.admin->apply_key(false);
    (void)f.back_up();
    const std::string id = f.admin->restore("revisor", "")["id"].get<std::string>();
    const std::string drill = restored_name("concordia", "drill", f.now);
    f.server.databases[drill] = {};
    f.server.databases["other_restore_20200101000000"] = {};
    f.now += kDay + 1000;
    LAPILLI_CHECK_EQ(f.admin->prune()["droppedDatabases"].dump(), "[\"" + drill + "\"]");
    f.job_env["PG_BACKUP_RETENTION_DAYS"] = "2";
    f.now += kDay;
    LAPILLI_CHECK_EQ(f.admin->prune()["droppedDatabases"].dump(), "[\"" + id + "\"]");
    LAPILLI_CHECK_EQ(load_record(f.folders.restores_dir, id)["state"].get<std::string>(), "discarded");
    LAPILLI_CHECK(!f.admin->prune().contains("databaseError"));
    f.server.up = false;
    LAPILLI_CHECK_EQ(f.admin->prune()["databaseError"].get<std::string>(), "could not connect");
    LAPILLI_CHECK(f.server.databases.contains("other_restore_20200101000000"));
}

LAPILLI_TEST("the routes check what they are given") {
    Fixture f;
    backend::ApiRouter router{backend::ApiRouterOptions{{}, {}, [](int, const std::string&, const Json&) {}, [] { return std::string("id"); }, [] { return 0LL; }}};
    std::vector<std::string> logs;
    backend::add_pg_backup_routes(router, *f.admin, [&logs](const std::string& name, int level, const std::string& message, const Json& fields) { logs.push_back(name + " " + std::to_string(level) + " " + message + " " + fields.dump()); });
    const auto ask = [&router](const std::string& method, const std::string& path, const std::string& body) {
        backend::LocalRequest request;
        request.method = method;
        request.path = path;
        request.target = path;
        request.body = body;
        request.headers = {{"host", "127.0.0.1:17332"}, {"content-type", "application/json"}};
        const auto answer = router.handle(request);
        return answer ? std::to_string(answer->status) + " " + answer->body : std::string("none");
    };
    const std::string root = "/api/v1/pg-backup";
    LAPILLI_CHECK_EQ(ask("POST", root + "/key", R"({"rotate":"x"})"), R"(400 {"error":"invalid_body"})");
    LAPILLI_CHECK_EQ(ask("POST", root + "/drill", R"({"generation":"x"})"), R"(400 {"error":"invalid_body"})");
    LAPILLI_CHECK_EQ(ask("POST", root + "/restore", "{}"), R"(400 {"error":"invalid_body"})");
    LAPILLI_CHECK_EQ(ask("POST", root + "/restore/X/publish", "{}"), R"(400 {"error":"invalid_id"})");
    LAPILLI_CHECK_EQ(ask("POST", root + "/restore/concordia_restore_20260101000000/other", "{}"), R"(404 {"error":"not_found"})");
    LAPILLI_CHECK(ask("POST", root + "/key", "").starts_with("200 {\"key_id\":"));
    LAPILLI_CHECK_EQ(ask("POST", root + "/restore", R"({"database":"revisor"})"), R"(500 {"error":"failed","message":"there is no complete generation"})");
    LAPILLI_CHECK_EQ(logs.size(), 2u);
    LAPILLI_CHECK_EQ(logs[0], R"(excubitor.pg-backup 30 pg-backup operation finished {"operation":"key"})");
}
