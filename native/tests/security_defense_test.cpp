// Domain: intrusion
// Stage 5h: the daily defense watch and the security reports, against what the Node version made of the same records
// (native/tests/fixtures/intrusion.json, scripts/native/make-intrusion-fixtures.ts).
#include "backend/intrusion_routes.hpp"
#include "security_defense/baseline.hpp"
#include "security_defense/defense.hpp"
#include "security_defense/inventory.hpp"
#include "security_defense/report.hpp"
#include "security_reports/reports.hpp"
#include "support/guard_fixture.hpp"

#include <lapilli/test/check.hpp>

#include <algorithm>
#include <atomic>
#include <filesystem>

#ifndef _WIN32
#include <unistd.h>
#endif

using namespace excubitor;
using namespace excubitor::security_defense;
using test::guard_fixture;
using test::text_of;

namespace {

netwatch::AssessedDestination destination_of(const Json& value) {
    netwatch::AssessedDestination out;
    out.destination.remote = text_of(value, "remote");
    out.destination.country = fields::text(value, "country");
    out.destination.domains = value.at("domains").get<std::vector<std::string>>();
    out.destination.ports = value.at("ports").get<std::vector<int>>();
    out.destination.first_seen_ms = value.at("firstSeenMs").get<long long>();
    out.destination.last_seen_ms = value.at("lastSeenMs").get<long long>();
    out.destination.packets = value.at("packets").get<long long>();
    for (const Json& owner : value.at("owners")) out.destination.owners.push_back({owner.at("pid").get<long long>(), fields::text(owner, "name"), fields::text(owner, "service")});
    out.reasons = value.at("assessment").at("reasons").get<std::vector<std::string>>();
    return out;
}

std::vector<Fingerprint> fingerprints(const Json& rows) {
    std::vector<Fingerprint> out;
    for (const Json& row : rows) out.push_back({text_of(row, "asset"), text_of(row, "hash"), fields::text(row, "localPath")});
    return out;
}

/** A day's rows of one table by rule and asset (or source and state) with their counts. */
long long count_of(const Json& data, const char* table, const std::string& first, const std::string& second = "") {
    long long sum = 0;
    for (const Json& row : data.at(table)) {
        const std::string a = text_of(row, table == std::string("findings") ? "rule" : "source");
        const std::string b = text_of(row, table == std::string("findings") ? "asset" : "state");
        if (a == first && (second.empty() || b == second)) sum += row.at("count").get<long long>();
    }
    return sum;
}

constexpr long long kNoon = 1767322800000;  // 2026-01-02 12:00 in Japan
constexpr long long kMinute = 60000;

struct Watched {
    test::TempDir folder;
    long long now = kNoon;
    std::vector<std::string> sent;
    bool offline = false;
    FileInventory files;
    HostObservation host;
    std::vector<monitor::ProcEntry> processes;
    std::optional<netwatch::NetwatchSnapshot> network;
    std::vector<std::string> log;

    DefenseOptions options(Json config = Json::object()) {
        DefenseOptions out;
        out.config = parse_config(config);
        out.site = "hq";
        out.database_path = folder.file("data/security-defense.sqlite");
        out.sources.files = [this] { return files; };
        out.sources.host = [this](long long) { return host; };
        out.sources.processes = [this] {
            auto snapshot = std::make_shared<monitor::ProcessSnapshot>();
            snapshot->processes = processes;
            return monitor::ProcessSnapshotPtr(snapshot);
        };
        out.sources.network = [this] { return network; };
        out.send = [this](const std::string& message) {
            sent.push_back(message);
            if (offline) throw std::runtime_error("offline");
        };
        out.now_ms = [this] { return now; };
        out.log = [this](int, const std::string& message, const Json&) { log.push_back(message); };
        return out;
    }
    [[nodiscard]] Json today() { return DefenseStore(folder.file("data/security-defense.sqlite")).data(jst_day(now)); }
};

backend::ApiRouterOptions router_options() {
    backend::ApiRouterOptions options;
    options.log = [](int, const std::string&, const Json&) {};
    options.new_id = [] { return std::string("id"); };
    options.now_ms = [] { return 0LL; };
    return options;
}

backend::LocalResponse ask(const backend::ApiRouter& router, const std::string& method, const std::string& path, const std::string& body = "") {
    backend::LocalRequest request;
    request.method = method;
    request.target = path;
    request.path = path;
    request.headers = {{"Host", "localhost:17332"}, {"Content-Type", "application/json"}};
    request.remote_address = "127.0.0.1";
    request.body = body;
    const auto answer = router.handle(request);
    LAPILLI_CHECK(answer.has_value());
    return *answer;
}

} // namespace

LAPILLI_TEST("the settings of the watch are accepted and refused as in Node") {
    for (const Json& row : guard_fixture("defenseConfigs")) {
        bool accepted = true;
        try {
            (void)parse_config(row.at("document"));
        } catch (const std::exception&) {
            accepted = false;
        }
        if (accepted != row.at("accepted").get<bool>()) LAPILLI_CHECK_EQ(row.at("document").dump(), "");
    }
    Config config = parse_config(guard_fixture("defenseConfigs").at(1).at("document"));
    add_services(config, {"app", "other", "other"});
    LAPILLI_CHECK_EQ(config.services.size(), 2u);
    LAPILLI_CHECK(config.services[0].configured && !config.services[1].configured);
}

LAPILLI_TEST("days are Japan's") {
    for (const Json& row : guard_fixture("days")) {
        const long long at = row.at("at").get<long long>();
        LAPILLI_CHECK_EQ(jst_day(at), text_of(row, "day"));
        LAPILLI_CHECK_EQ(report_day(at, 9).value_or(""), text_of(row, "report"));
    }
}

LAPILLI_TEST("what is kept of a destination, a day and its message are Node's") {
    for (const Json& row : guard_fixture("evidence")) {
        const auto evidence = network_evidence(destination_of(row.at("destination")));
        LAPILLI_CHECK_EQ(evidence ? evidence->dump() : "null", row.at("evidence").dump());
    }
    const Json& wanted = guard_fixture("store");
    const test::TempDir folder;
    DefenseStore store(folder.file("data/defense.sqlite"));
    for (const Json& call : wanted.at("calls")) {
        const std::string name = call.at(0).get<std::string>();
        const long long at = call.at(1).get<long long>();
        const auto text = [&call](std::size_t i) { return call.at(i).get<std::string>(); };
        if (name == "count") store.count(at, text(2), text(3), text(4), call.at(5).get<int>());
        else if (name == "metric") store.metric(at, text(2), call.at(3).get<long long>());
        else if (name == "finding") store.finding(at, text(2), text(3));
        else if (name == "coverage") store.coverage(at, text(2), text(3));
        else store.network(at, call.at(2));
    }
    const Json data = store.data(text_of(wanted, "day"));
    LAPILLI_CHECK_EQ(test::same(data), test::same(wanted.at("data")));
    LAPILLI_CHECK_EQ(daily_message("hq", data), text_of(wanted, "message"));
    LAPILLI_CHECK_EQ(daily_message("hq", store.data("2020-01-01")), text_of(wanted, "empty"));
    store.prune(kNoon + 100LL * 86400000);
    LAPILLI_CHECK(store.data(text_of(wanted, "day")).at("counts").empty());
}

LAPILLI_TEST("no table takes more than a thousand different entries a day") {
    const test::TempDir folder;
    DefenseStore store(folder.file("defense.sqlite"));
    for (int i = 0; i < 1003; ++i) {
        store.finding(kNoon, "rule", std::to_string(i));
        store.metric(kNoon, "metric" + std::to_string(i), 1);
    }
    const Json data = store.data(jst_day(kNoon));
    LAPILLI_CHECK_EQ(data.at("findings").size(), 1001u);
    LAPILLI_CHECK_EQ(count_of(data, "findings", "finding_capacity", "overflow"), 3);
    LAPILLI_CHECK_EQ(data.at("metrics").size(), 1001u);
}

LAPILLI_TEST("only a person's approval makes a baseline") {
    const Json& wanted = guard_fixture("baseline");
    const long long at = wanted.at("at").get<long long>();
    const test::TempDir folder;
    DefenseStore store(folder.file("defense.sqlite"));
    Baseline baseline(store);
    LAPILLI_CHECK(baseline.candidate().is_null());
    baseline.observe(fingerprints(wanted.at("first")), true, at);
    const std::string digest = text_of(wanted.at("review"), "digest");
    LAPILLI_CHECK_EQ(baseline.candidate().dump(), wanted.at("review").dump());
    LAPILLI_CHECK_EQ(baseline.status().dump(), wanted.at("before").dump());
    LAPILLI_CHECK(!baseline.approve("x", "note", at + 1) && !baseline.approve(digest, "note", at + 600001) && !baseline.approve(digest, "note", at - 1));
    LAPILLI_CHECK(baseline.approve(digest, "note", at + 1));
    baseline.observe(fingerprints(wanted.at("second")), false, at + 2);
    baseline.observe(fingerprints(wanted.at("second")), true, at + 3);
    LAPILLI_CHECK_EQ(baseline.status().dump(), wanted.at("after").dump());
    LAPILLI_CHECK_EQ(store.state("baseline").value_or(""), text_of(wanted, "stored"));
    LAPILLI_CHECK_EQ(store.state("baseline_approval").value_or(""), text_of(wanted, "approval"));
    LAPILLI_CHECK_EQ(test::same(store.data(jst_day(at)).at("coverage")), test::same(wanted.at("data").at("coverage")));
    for (const Json& row : wanted.at("data").at("findings")) {
        LAPILLI_CHECK_EQ(count_of(store.data(jst_day(at)), "findings", text_of(row, "rule"), text_of(row, "asset")), row.at("count").get<long long>());
    }
}

LAPILLI_TEST("only sshd's own words about a sign-in count") {
    for (const Json& row : guard_fixture("ssh")) {
        const auto signal = parse_ssh_message(text_of(row, "message"), 5);
        const Json& wanted = row.at("signal");
        LAPILLI_CHECK_EQ(signal.has_value(), !wanted.is_null());
        if (!signal) continue;
        LAPILLI_CHECK_EQ(signal->kind, text_of(wanted, "kind"));
        LAPILLI_CHECK_EQ(signal->actor, text_of(wanted, "actor"));
    }
    const std::string line = R"({"MESSAGE":"Failed password for a from 1.2.3.4 port 5 ssh2","__REALTIME_TIMESTAMP":"2000123"})";
    LAPILLI_CHECK_EQ(read_journal(line + "\n" + R"({"MESSAGE":[1,2],"__REALTIME_TIMESTAMP":"1"})" + "\n", 1000)->size(), 1u);
    LAPILLI_CHECK(read_journal(line, 2000)->empty());
    LAPILLI_CHECK(!read_journal("not json", 0));
    const auto events = read_windows_events(R"([{"at":"2026-01-02T03:04:05.1234567Z","Message":"sshd: Accepted publickey for a from 1.2.3.4 port 5"},{"at":"x","Message":""}])", 0);
    LAPILLI_CHECK_EQ(events.size(), 1u);
    LAPILLI_CHECK_EQ(events[0].kind, "ssh_success");
    LAPILLI_CHECK_EQ(read_windows_inventory(R"({"users":[],"tasks":[{"a":1}],"autorun":[]})").at(1).asset, "windows_tasks");
    bool refused = false;
    try {
        (void)read_windows_inventory(R"({"users":[]})");
    } catch (const std::exception&) {
        refused = true;
    }
    LAPILLI_CHECK(refused);
}

LAPILLI_TEST("files are known by their fingerprint, and what cannot be read is counted") {
    const test::TempDir folder;
    folder.write("service/package.json", "{}");
    folder.write("service/dist/main.js", "x");
    folder.write("watched/a/b/deep/file", "x");
    folder.write("watched/one", "1");
    const std::string catalog = R"({"services":[{"code":"a","cwd":")" + folder.file("service") + R"(","command":"node dist/main.js --x"},{"code":"b"}]})";
    const test::FakeEnv env({{"HOME", folder.file("home")}, {"USERPROFILE", folder.file("home")}});
    const auto look = [&] { return file_inventory(lapilli::json::parse(catalog), {"watched"}, folder.str(), env); };
    const auto hash_of = [&](const FileInventory& found, const std::string& name) {
        for (const Fingerprint& entry : found.entries) {
            std::string path = entry.path.value_or("");
            std::replace(path.begin(), path.end(), '\\', '/');
            if (path.ends_with(name)) return entry.hash;
        }
        return std::string("(missing)");
    };
    const FileInventory before = look();
    // "watched/a/b/deep" is one folder too deep.
    LAPILLI_CHECK(before.errors >= 1);
    LAPILLI_CHECK_EQ(hash_of(before, "service/dist/main.js").size(), 64u);
    LAPILLI_CHECK_EQ(hash_of(before, "service/yarn.lock"), "absent");
    LAPILLI_CHECK_EQ(hash_of(before, ".ssh/authorized_keys"), "absent");
    folder.write("watched/one", "2");
    const FileInventory after = look();
    LAPILLI_CHECK(hash_of(before, "watched/one") != hash_of(after, "watched/one"));
    LAPILLI_CHECK_EQ(hash_of(before, "watched"), hash_of(after, "watched"));
    folder.write("watched/two", "2");
    LAPILLI_CHECK(hash_of(look(), "watched") != hash_of(before, "watched"));
#ifndef _WIN32
    LAPILLI_CHECK_EQ(hash_of(before, "service/package.json"),
                     lapilli::crypto::sha256_hex(std::to_string(0100644) + ":" + std::to_string(::getuid()) + ":" + std::to_string(::getgid()) + ":{}"));
#endif
}

LAPILLI_TEST("a look every five minutes, and a report once the hour has come") {
    Watched site;
    site.host = {"healthy", "healthy", {}, {{"windows_users", "1", std::nullopt}}};
    for (int i = 0; i < 6; ++i) site.host.auth.push_back({kNoon - 1000 + i, "ssh_failure", "actor"});
    site.host.auth.push_back({kNoon - 1, "ssh_success", "actor"});
    site.host.auth.push_back({kNoon + 9999999, "ssh_success", "later"});
    monitor::ProcEntry process;
    process.name = "no de\u3042.exe";
    site.processes = {process};
    Defense defense(site.options(guard_fixture("defenseConfigs").at(1).at("document")));
    defense.tick();
    Json data = site.today();
    LAPILLI_CHECK_EQ(count_of(data, "findings", "ssh_failure", "actor"), 6);
    LAPILLI_CHECK_EQ(count_of(data, "findings", "ssh_success_after_failures", "actor"), 1);
    LAPILLI_CHECK_EQ(count_of(data, "findings", "ssh_success"), 1);
    for (const auto& [source, state] : {std::pair("ssh", "healthy"), {"files", "healthy"}, {"baseline", "unapproved"}, {"process_history", "first_observation"}, {"tshark", "unavailable"},
                                        {"authentication_routes", "partially_configured"}, {"runtime", "startup_partial_day"}, {"host_history", "startup_gap"}}) {
        LAPILLI_CHECK_EQ(std::string(source) + std::to_string(count_of(data, "coverage", source, state)), std::string(source) + "1");
    }
    LAPILLI_CHECK_EQ(text_of(defense.status(), "state"), "running");
    LAPILLI_CHECK(site.sent.empty());

    // The same minute's next round looks at nothing; five minutes later a new program is noticed.
    site.now += kMinute;
    site.host.auth.clear();
    defense.tick();
    LAPILLI_CHECK_EQ(count_of(site.today(), "coverage", "ssh", "healthy"), 1);
    process.name = "new.exe";
    site.processes.push_back(process);
    site.now += 5 * kMinute;
    defense.tick();
    data = site.today();
    LAPILLI_CHECK_EQ(count_of(data, "findings", "new_process_name", "new.exe"), 1);
    LAPILLI_CHECK_EQ(count_of(data, "findings", "new_process_name"), 1);

    // The next day at nine: one message, also when nobody knows whether it arrived.
    site.now = kNoon + 21LL * 60 * kMinute;
    site.offline = true;
    defense.tick();
    defense.tick();
    LAPILLI_CHECK_EQ(site.sent.size(), 1u);
    LAPILLI_CHECK(site.sent[0].find("2026-01-02 (JST) / hq") != std::string::npos);
    LAPILLI_CHECK_EQ(text_of(defense.reports()["reports"][0], "delivery"), "attempted_unknown");
    LAPILLI_CHECK_EQ(count_of(site.today(), "coverage", "runtime", "observation_gap"), 1);
    LAPILLI_CHECK_EQ(site.log.size(), 1u);
}

LAPILLI_TEST("traffic is counted by what was added since the last look") {
    Watched site;
    site.host = {"healthy", "healthy", {}, {}};
    netwatch::NetwatchSnapshot snapshot;
    snapshot.status.state = "running";
    snapshot.attribution.state = "off";
    snapshot.destinations = {destination_of(guard_fixture("evidence").at(0).at("destination"))};
    site.network = snapshot;
    Defense defense(site.options());
    defense.tick();
    LAPILLI_CHECK(site.today().at("metrics").empty());
    for (const long long packets : {9, 2}) {
        site.now += 5 * kMinute;
        site.network->destinations[0].destination.packets = packets;
        defense.tick();
    }
    const Json data = site.today();
    LAPILLI_CHECK_EQ(data.at("metrics").at(0).dump(), R"({"name":"network_country_US","value":6})");
    LAPILLI_CHECK_EQ(count_of(data, "findings", "network_direct-ip", "203.0.113.5"), 2);
    LAPILLI_CHECK_EQ(count_of(data, "coverage", "network_process_attribution", "off"), 3);
    LAPILLI_CHECK_EQ(defense.network(std::nullopt)->at("network").at(0).at("count").get<int>(), 2);
    LAPILLI_CHECK(!defense.network("2026-02-30") && !defense.network("x") && defense.network("2026-02-28"));
}

LAPILLI_TEST("a report is kept as given, and only a whole one is taken") {
    for (const Json& row : guard_fixture("reports")) LAPILLI_CHECK_EQ(security_reports::parse_input(row.at("body")).has_value(), row.at("accepted").get<bool>());
    const test::TempDir folder;
    backend::ApiRouter router{router_options()};
    long long now = kNoon;
    int next = 0;
    backend::SecurityReportDeps deps;
    deps.folder = folder.file("data/security-reports");
    deps.exists = [](const std::string& code) { return code == "svc"; };
    deps.new_id = [&next] { return "00000000-0000-4000-8000-00000000000" + std::to_string(next++); };
    deps.now_ms = [&now] { return now; };
    backend::add_security_report_routes(router, std::move(deps));
    const std::string path = "/api/v1/services/svc/security-report";
    LAPILLI_CHECK_EQ(ask(router, "GET", path).body, R"({"report":null})");
    LAPILLI_CHECK_EQ(ask(router, "GET", "/api/v1/services/other/security-report").status, 404);
    LAPILLI_CHECK_EQ(ask(router, "GET", "/api/v1/services/-x/security-report").status, 400);
    LAPILLI_CHECK_EQ(ask(router, "POST", path, "{}").status, 400);
    LAPILLI_CHECK_EQ(ask(router, "POST", path, std::string(1024 * 1024 + 1, ' ')).status, 413);
    Json body = guard_fixture("reports").at(0).at("body");
    LAPILLI_CHECK_EQ(ask(router, "POST", path, body.dump()).status, 201);
    now += 1000;
    body["author"] = "b";
    const auto second = ask(router, "POST", path, body.dump());
    LAPILLI_CHECK_EQ(ask(router, "GET", path).body, second.body);
    LAPILLI_CHECK_EQ(lapilli::json::parse(second.body)["report"]["recordedAt"].get<std::string>(), "2026-01-02T03:00:01.000Z");
    int files = 0;
    for (const auto& entry : std::filesystem::directory_iterator(lapilli::fs::from_utf8(folder.file("data/security-reports/svc")))) {
        ++files;
        lapilli::fs::write_file(entry.path(), "{}");
    }
    LAPILLI_CHECK_EQ(files, 2);
    LAPILLI_CHECK_EQ(ask(router, "GET", path).status, 500);
}
