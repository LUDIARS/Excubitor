// Domain: update
// Stage 6g: the two jobs a scheduled task runs, ergo-watch (src/update/ergo-watch/*.test.ts) and package-audit
// (src/update/package-audit/*.test.ts), with a made-up ergo_pkg, npm and network. Against the Node version:
// tests/parity/watch-parity.mjs.
#include "notify/discord_messages.hpp"
#include "support/test_support.hpp"
#include "update/ergo_watch/job.hpp"
#include "update/ergo_watch/messages.hpp"
#include "update/ergo_watch/redact.hpp"
#include "update/package_audit/audit.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/test/check.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

using namespace excubitor;
using lapilli::Json;

namespace {

using lapilli::http::ClientRequest;
using lapilli::http::ClientResponse;

Json json_of(const std::string& text) { return lapilli::json::parse(text); }
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

ClientResponse answer(int status, const std::string& body) {
    ClientResponse response;
    response.status = status;
    response.body = body;
    return response;
}

process::ExecResult ran(const std::string& out, long long code = 0, const std::string& err = "") {
    process::ExecResult result;
    result.ok = code == 0;
    result.code = code;
    result.stdout_text = out;
    result.stderr_text = err;
    return result;
}

const Json& sample_events() {
    static const Json kEvents = ergo_watch::parse_events(json_of(test::fixture("ergo-watch-events.json")));
    return kEvents;
}

Json sample_event(const std::string& kind) {
    for (const auto& event : sample_events()["events"]) {
        if (event["kind"] == kind) return event;
    }
    throw std::runtime_error("no sample of " + kind);
}

/** 08:00 or so on some day, in this computer's time zone. */
long long at_local(int hour) {
    std::tm parts{};
    parts.tm_year = 126;
    parts.tm_mon = 9;
    parts.tm_mday = 15;
    parts.tm_hour = hour;
    parts.tm_isdst = -1;
    return static_cast<long long>(std::mktime(&parts)) * 1000;
}

/** A checkout Ergo looks at, its catalog, and the calls that went out. */
struct ErgoSite {
    test::TempDir dir;
    test::FakeEnv env;
    ergo_watch::JobInput input;
    std::vector<ClientRequest> posts;
    std::vector<std::string> watch_args;
    Json events = sample_events()["events"];
    int status = 200;
    std::string body = R"({"delivered":4,"failed":[]})";

    ErgoSite() {
        std::filesystem::create_directories(lapilli::fs::from_utf8(dir.file("host/.git")));
        dir.write("host/.ergo/watch-report.json", R"({"schema":1,"host":"Ln","generated_at":"x","pending":[]})");
        Json service = json_of(R"({"code":"ln","ergo_watch":true})");
        service["cwd"] = dir.file("host");
        input.catalog = json_of(R"({"services":[{"code":"revisor","port":18000},{"code":"concordia","port":11111,"disabled":true}]})");
        input.catalog["services"].push_back(service);
        input.config = ergo_watch::parse_config(json_of("{}"));
        input.state_dir = dir.file("state");
        input.now_ms = at_local(8);
        input.deliver = true;
        input.run_id = "run-1";
        input.env = &env;
        input.exec = [this](const std::string&, const std::vector<std::string>& args, const std::string&, std::chrono::milliseconds, bool) {
            watch_args = args;
            Json file = sample_events();
            file["events"] = events;
            dir.write("state/out/events.json", lapilli::json::stringify(file));
            return ran("");
        };
        input.fetch = [this](const ClientRequest& request) {
            posts.push_back(request);
            return answer(status, body);
        };
    }
};

/** npm and the global CLIs, all answered from `replies` ("outdated" …) and the network from `releases`. */
struct AuditSite {
    test::TempDir dir;
    test::FakeEnv env;
    package_audit::AuditOptions options;
    std::mutex mutex;
    std::vector<std::string> asked;
    std::map<std::string, process::ExecResult> replies;
    std::string releases = "[]";

    AuditSite() {
#ifdef _WIN32
        const char* const node = "bin/node.exe";
#else
        const char* const node = "bin/node";
#endif
        dir.write(node, "");
        dir.write("npm-cli.js", "");
        env.set("PATH", dir.file("bin"));
        env.set("HOME", dir.file("home"));
        env.set("USERPROFILE", dir.file("home"));
        env.set("EXCUBITOR_NPM_CLI", dir.file("npm-cli.js"));
        options.catalog = json_of(R"({"services":[]})");
        options.config = package_audit::parse_config(json_of("{}"));
        options.cwd = dir.str();
        options.captured_at = "2026-07-31T00:00:00.000Z";
        options.env = &env;
        options.exec = [this](const std::string& command, const std::vector<std::string>& args, const std::string& cwd, std::chrono::milliseconds, bool) {
            std::string line = has(command, "node") && args.size() > 1 ? "npm" : command;
            for (const auto& argument : args) {
                if (!has(argument, "npm-cli.js")) line += " " + argument;
            }
            line += " @" + cwd.substr(cwd.find_last_of("/\\") + 1);
            const std::lock_guard lock(mutex);
            asked.push_back(line);
            for (const auto& [start, reply] : replies) {
                if (line.starts_with(start)) return reply;
            }
            return ran("{}");
        };
        options.fetch = [this](const ClientRequest&) { return answer(200, releases); };
    }
    void add_project(const std::string& name, const std::string& folder) {
        dir.write(folder + "/package.json", "{}");
        Json service = Json::object();
        service["code"] = name;
        service["cwd"] = dir.file(folder);
        options.catalog["services"].push_back(service);
    }
    Json audit() { return package_audit::audit_packages(options); }
};

bool has_issue(const Json& report, const std::string& code) {
    return std::any_of(report["issues"].begin(), report["issues"].end(), [&code](const Json& issue) { return issue["code"] == code; });
}

} // namespace

LAPILLI_TEST("discord messages: blocks are packed, cut at line ends and never too long") {
    LAPILLI_CHECK_EQ(notify::pack_discord_messages({"a", "b"}).at(0), "a\n\nb");
    const auto lines = notify::split_discord_block("aaa bbb\nccc", 8);
    LAPILLI_CHECK_EQ(lines.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(lines[0], "aaa bbb");
    LAPILLI_CHECK_EQ(notify::split_discord_block("aaaaaaaa bbb", 8).at(0), "aaaaaaaa");
    std::string oversized = "あ";
    for (int i = 0; i < 1500; ++i) oversized += " word";
    std::size_t words = 0;
    for (const auto& message : notify::pack_discord_messages({"first", oversized, "last"})) {
        LAPILLI_CHECK(lapilli::text::js_length(message) <= notify::kDiscordMessageLimit);
        words += static_cast<std::size_t>(std::count(message.begin(), message.end(), 'w'));
    }
    LAPILLI_CHECK_EQ(words, std::size_t{1500});
    LAPILLI_CHECK_EQ(notify::escape_discord("a_b-c!"), "a\\_b\\-c\\!");
}

LAPILLI_TEST("redact: JSON values, credentials, addresses, paths and long hex runs go") {
    const std::string secret = "0c5b2f2e-1d1e-4a8e-9b51-3a1e0f3c2d4b";
    const std::string pair = "{\"client_secret\": \"" + secret + "\",\"API-KEY\" : \"a\\\"b\\u00e9\",\"password\":\"\",\"name\":\"kept\"}";
    const std::string clean = R"({"client_secret": "[redacted]","API-KEY" : "[redacted]","password":"","name":"kept"})";
    LAPILLI_CHECK_EQ(ergo_watch::redact_value(pair), clean);
    LAPILLI_CHECK_EQ(ergo_watch::find_secret_leaks(pair).size(), std::size_t{2});
    LAPILLI_CHECK(ergo_watch::find_secret_leaks(clean).empty());
    LAPILLI_CHECK_EQ(ergo_watch::redact_value("token=x Bearer y https://a.invalid/b /tmp/sample 0123456789abcdef0123456789abcdef"), "[redacted] [redacted] [url] [path] [hex]");
    LAPILLI_CHECK_EQ(ergo_watch::redact_value("D:/work/x　\\\\host\\share (/home/me/x) a/home/x E:\\y"), "[path]　[path] ([path] a/home/x [path]");
    LAPILLI_CHECK_EQ(ergo_watch::redact_value("mytoken=1 0123456789abcdef0123456789abcdefg"), "mytoken=1 0123456789abcdef0123456789abcdefg");
    LAPILLI_CHECK_EQ(ergo_watch::redact_value("日本語のまま"), "日本語のまま");
}

LAPILLI_TEST("ergo-watch: an event reads well and gives nothing away") {
    for (const auto& event : sample_events()["events"]) {
        for (const auto& message : ergo_watch::format_event_message(event)) {
            LAPILLI_CHECK(ergo_watch::find_secret_leaks(message).empty());
            for (const char* hidden : {"example.invalid", "abc123", "D:/work", "secret task title", "secret-branch", "0c5b2f2e"}) LAPILLI_CHECK(!has(message, hidden));
        }
    }
    LAPILLI_CHECK_EQ(ergo_watch::format_event_message(sample_event("tag")).at(0),
                     "**Ln の依存 pictor (Pc) に新しいタグ `v2.3.0`** (今の pin は `v2.2.0 / 625d83d`、41 コミット先)\n"
                     "持ち主: Ergo のマニフェスト → 次の操作: `ergo_pkg update pictor --to v2.3.0`\nSTRICT で通ります。");
    const std::string track = ergo_watch::format_event_message(sample_event("track")).at(0);
    LAPILLI_CHECK(has(track, "`2222222`"));
    LAPILLI_CHECK(has(track, "前回の通知から +5"));
    LAPILLI_CHECK(has(ergo_watch::format_event_message(sample_event("review")).at(0), "Revisor local PR #128、由来: AI の委託"));
    Json merged = sample_event("review");
    merged["kind"] = "merged";
    merged["review"] = nullptr;
    LAPILLI_CHECK(has(ergo_watch::format_event_message(merged).at(0), "Revisor local PR —"));
}

LAPILLI_TEST("ergo-watch: the first run of the day posts events and one summary, private things apart") {
    ErgoSite site;
    const auto early = ergo_watch::run_job(site.input);
    LAPILLI_CHECK(early.ok);
    LAPILLI_CHECK_EQ(early.told["messages"], 4);
    LAPILLI_CHECK_EQ(early.told["sent"], 4);
    const std::vector<std::string> expected{"watch", "--host"};
    LAPILLI_CHECK(std::equal(expected.begin(), expected.end(), site.watch_args.begin()));
    LAPILLI_CHECK(std::find(site.watch_args.begin(), site.watch_args.end(), "http://127.0.0.1:18000") != site.watch_args.end());
    LAPILLI_CHECK(std::find(site.watch_args.begin(), site.watch_args.end(), "--concordia-url") == site.watch_args.end());
    const Json body = json_of(site.posts.at(0).body);
    LAPILLI_CHECK_EQ(body["source"], "ergo-watch");
    LAPILLI_CHECK_EQ(body["runId"], "run-1");
    LAPILLI_CHECK_EQ(body["messages"][3]["private"], true);
    LAPILLI_CHECK_EQ(site.posts[0].url, "http://127.0.0.1:11111/v1/events/package-updates");

    site.events = Json::array();
    site.input.now_ms = at_local(9);
    const auto summary = ergo_watch::run_job(site.input);
    LAPILLI_CHECK(has(summary.text, "日次要約 — 2026-10-15**\n前回の要約以降の新しい出来事 3 件"));
    LAPILLI_CHECK(has(summary.text, "**Ln** — 未解消なし"));
    LAPILLI_CHECK_EQ(summary.told["messages"], 2);
    site.input.now_ms = at_local(10);
    const auto later = ergo_watch::run_job(site.input);
    LAPILLI_CHECK_EQ(later.text, "新規なし");
    LAPILLI_CHECK(later.told["run_id"].is_null());
    LAPILLI_CHECK_EQ(site.posts.size(), std::size_t{2});
}

LAPILLI_TEST("ergo-watch: what Concordia did not take goes first the next time, with its old run id") {
    ErgoSite site;
    site.status = 503;
    site.body = R"({"error":"not configured"})";
    const auto failed = ergo_watch::run_job(site.input);
    LAPILLI_CHECK(!failed.ok);
    LAPILLI_CHECK_EQ(failed.told["error"], "concordia HTTP 503 not configured");
    LAPILLI_CHECK_EQ(failed.told["unsent"], 4);
    site.status = 200;
    site.body = R"({"delivered":4,"failed":[]})";
    site.input.run_id = "run-2";
    site.events = Json::array({sample_event("tag")});
    LAPILLI_CHECK(ergo_watch::run_job(site.input).ok);
    LAPILLI_CHECK_EQ(json_of(site.posts.at(1).body)["runId"], "run-1");
    LAPILLI_CHECK_EQ(json_of(site.posts.at(2).body)["runId"], "run-2");
    site.body = R"({"delivered":0,"failed":["x"]})";
    LAPILLI_CHECK_EQ(ergo_watch::run_job(site.input).told["error"], "concordia could not post 1 message(s)");
    site.status = 400;
    const auto refused = ergo_watch::run_job(site.input);
    LAPILLI_CHECK_EQ(refused.told["error"], "concordia rejected the batch (HTTP 400)");
    LAPILLI_CHECK_EQ(refused.told["unsent"], 0);
}

LAPILLI_TEST("ergo-watch: a batch that Concordia took and is still posting counts as sent") {
    ErgoSite site;
    site.status = 202;
    site.body = R"({"pending":true})";
    const auto taken = ergo_watch::run_job(site.input);
    LAPILLI_CHECK(taken.ok);
    LAPILLI_CHECK_EQ(taken.told["sent"], 4);
    LAPILLI_CHECK_EQ(taken.told["unsent"], 0);
}

LAPILLI_TEST("ergo-watch: more than 20 messages become numbered batches") {
    Json messages = Json::array();
    for (int i = 0; i < 41; ++i) {
        Json message = Json::object();
        message["channel"] = "public";
        message["content"] = "m" + std::to_string(i);
        messages.push_back(message);
    }
    const Json batches = ergo_watch::queue_batches(json_of(R"({"outbox":[],"concordia_outbox":[]})"), "run", messages);
    LAPILLI_CHECK_EQ(batches.size(), std::size_t{3});
    LAPILLI_CHECK_EQ(batches[2]["run_id"], "run#3");
    LAPILLI_CHECK_EQ(batches[2]["messages"][0]["text"], "m40");
    LAPILLI_CHECK_EQ(ergo_watch::new_run_id(1792026123456, "abcdef1234"), "ergo-watch-20261015T010203Z-abcdef12");
}

LAPILLI_TEST("ergo-watch: straight to Discord, private messages wait for their own webhook") {
    ErgoSite site;
    site.input.config["delivery"] = "discord";
    site.input.webhooks.for_public = "https://discord.com/api/webhooks/1/public";
    const auto sent = ergo_watch::run_job(site.input);
    LAPILLI_CHECK_EQ(sent.told["sent"], 3);
    LAPILLI_CHECK_EQ(sent.told["withheld"], 1);
    site.status = 500;
    const auto failed = ergo_watch::run_job(site.input);
    LAPILLI_CHECK_EQ(failed.told["error"], "Discord webhook failed with HTTP 500");
    LAPILLI_CHECK_EQ(failed.told["unsent"], 3);
    LAPILLI_CHECK(!has(lapilli::json::stringify(failed.told), "webhooks"));
}

LAPILLI_TEST("ergo-watch: a failed run tells why without paths, and old events are not told again") {
    ErgoSite site;
    (void)ergo_watch::run_job(site.input);
    site.input.exec = [](const std::string&, const std::vector<std::string>&, const std::string&, std::chrono::milliseconds, bool) { return ran("", 3, "cannot read /home/me/x\n"); };
    const auto failed = ergo_watch::run_job(site.input);
    LAPILLI_CHECK_EQ(failed.told["error"], "ergo_pkg watch failed (exit 3): cannot read [path]");
    LAPILLI_CHECK(!std::filesystem::exists(lapilli::fs::from_utf8(site.dir.file("state/out/events.json"))));
}

LAPILLI_TEST("ergo-watch: checkouts are watched once, and private wins") {
    test::TempDir dir;
    std::filesystem::create_directories(lapilli::fs::from_utf8(dir.file("a/.git")));
    std::filesystem::create_directories(lapilli::fs::from_utf8(dir.file("a/sub")));
    std::filesystem::create_directories(lapilli::fs::from_utf8(dir.file("plain")));
    Json catalog = json_of(R"({"services":[{"code":"one","ergo_watch":true},{"code":"two","ergo_watch":{"private":true}},{"code":"lost","ergo_watch":true},{"code":"none","ergo_watch":true},{"code":"off","ergo_watch":false}]})");
    catalog["services"][0]["cwd"] = dir.file("a");
    catalog["services"][1]["cwd"] = dir.file("a/sub");
    catalog["services"][2]["cwd"] = dir.file("plain");
    const auto found = ergo_watch::collect_hosts(catalog, "");
    LAPILLI_CHECK_EQ(found.hosts.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(found.hosts.at(0).service_codes.size(), std::size_t{2});
    LAPILLI_CHECK(found.hosts[0].is_private);
    LAPILLI_CHECK_EQ(found.issues.size(), std::size_t{2});
}

LAPILLI_TEST("package-audit: versions are sorted into safe, major and native") {
    using package_audit::is_breaking_change;
    LAPILLI_CHECK(!is_breaking_change("1.2.3", "1.9.0"));
    LAPILLI_CHECK(is_breaking_change("1.2.3", "2.0.0"));
    LAPILLI_CHECK(is_breaking_change("0.1.9", "0.2.0"));
    LAPILLI_CHECK(!is_breaking_change("v0.2.0", "0.2.1-beta.1"));
    LAPILLI_CHECK(is_breaking_change("linked", "1.0.0"));
    LAPILLI_CHECK(is_breaking_change(std::nullopt, "1.0.0"));
    LAPILLI_CHECK_EQ(package_audit::version_in("tool v1.2.3-rc.1 (x)").value(), "1.2.3-rc.1");
    LAPILLI_CHECK_EQ(package_audit::version_in("build 7, 10.20.30.").value(), "10.20.30");
    LAPILLI_CHECK(!package_audit::version_in("no version 1.2").has_value());
}

LAPILLI_TEST("package-audit: a package that is built here is told apart") {
    test::TempDir dir;
    dir.write("a/package.json", R"({"scripts":{"install":"x && node-gyp rebuild","test":"my-node-gyp-like"},"dependencies":{"nan":"1"},"binary":{}})");
    const auto found = package_audit::detect_native(dir.file("a"));
    LAPILLI_CHECK(found.requires_rebuild);
    LAPILLI_CHECK_EQ(lapilli::text::js_join(found.reasons, "|"), "binary manifest|depends on nan|install script|test script");
    dir.write("b/package.json", R"({"scripts":{"build":"napi  build","other":"xnode-gyp"}})");
    LAPILLI_CHECK_EQ(lapilli::text::js_join(package_audit::detect_native(dir.file("b")).reasons, "|"), "build script");
    LAPILLI_CHECK(!package_audit::detect_native(dir.file("missing")).requires_rebuild);
}

LAPILLI_TEST("package-audit: a diagnostic loses paths, credentials and addresses") {
    LAPILLI_CHECK_EQ(package_audit::sanitize_diagnostic("C:\\w\\p failed, C:/w/p too, /me/x _authToken=abc https://private.invalid/x", "C:\\w\\p", "/me"),
                     "[audit-target] failed, [audit-target] too, [home]/x [redacted] [url]");
}

LAPILLI_TEST("package-audit: projects are gathered into one report") {
    AuditSite site;
    site.add_project("beta", "one");
    site.add_project("alpha", "two");
    site.add_project("alpha", "two");
    site.dir.write("two/package-lock.json", "{}");
    site.replies["npm outdated --json @"] = ran(R"({"x":{"current":"1.0.0","wanted":"1.1.0","latest":"1.1.0","type":"dependencies"},"y":{"wanted":"1.0.0","latest":"2.0.0"},"gone":{"current":"1.0.0"}})", 1);
    site.replies["npm audit --json"] = ran(R"({"vulnerabilities":{"y":{"severity":"high","range":"<2","via":["x",{"title":"Bad","url":"https://github.com/advisories/GHSA-1"},{"title":"Other","url":"https://example.invalid/advisories/1"}],"fixAvailable":{"version":"2.0.0","isSemVerMajor":true}}}})", 1);
    site.replies["npm view x@1.1.0 "] = ran(R"({"repository":{"url":"git+https://github.com/o/r.git"},"homepage":"https://example.invalid"})");
    site.replies["npm view y@2.0.0 "] = ran("", 1, "no such version");
    site.releases = R"([{"tag_name":"x@1.1.0","body":"## Fixed <!-- hidden -->\n* a\n* `b`","html_url":"https://example.invalid/x"}])";
    site.options.global = false;
    const Json report = site.audit();
    LAPILLI_CHECK_EQ(report["summary"]["total"], 2);
    LAPILLI_CHECK_EQ(report["updates"][0]["packageName"], "y");
    LAPILLI_CHECK_EQ(report["updates"][0]["category"], "major");
    LAPILLI_CHECK(report["updates"][0]["current"].is_null());
    LAPILLI_CHECK_EQ(report["updates"][1]["target"], "alpha, beta");
    LAPILLI_CHECK_EQ(report["updates"][1]["releaseNotes"], "Fixed a b");
    LAPILLI_CHECK_EQ(report["updates"][1]["releaseUrl"], "https://github.com/o/r/releases");
    LAPILLI_CHECK_EQ(report["vulnerabilities"][0]["advisoryUrls"].size(), std::size_t{1});
    LAPILLI_CHECK_EQ(report["vulnerabilities"][0]["advisoryTitles"].size(), std::size_t{2});
    LAPILLI_CHECK(has_issue(report, "npm_audit_lock_missing"));
    LAPILLI_CHECK(has_issue(report, "release_notes_metadata_failed"));
    const std::string text = package_audit::format_text(report);
    LAPILLI_CHECK(has(text, "更新 2件（安全 1 / メジャー 1 / ネイティブ 0）"));
    LAPILLI_CHECK(has(text, "• **y** 未導入 → 2.0.0（レンジ内 1.0.0） [メジャー/破壊的]"));
    LAPILLI_CHECK(has(text, "fix: 2.0.0 (major)\n  Bad\n  https://github.com/advisories/GHSA-1"));
}

LAPILLI_TEST("package-audit: a global CLI has to answer for itself") {
    AuditSite site;
    site.options.local = false;
    site.options.release_notes = false;
    site.dir.write("ws/package.json", R"({"version":"3.0.0"})");
    site.options.config = package_audit::parse_config(json_of(R"({"package_audit":{"include_unlisted_npm_globals":false,"global_cli":[
        {"id":"lost","command":"lost","npm_package":"@x/lost"},
        {"id":"ws","command":"ws-tool","workspace_package":"ws/package.json"},
        {"id":"fine","command":"fine","npm_package":"fine"}]}})"));
    site.replies["npm ls --global"] = ran(R"({"dependencies":{"@x/lost":{"version":"1.0.0"},"fine":{"version":"1.0.0"}}})");
    site.replies["npm outdated --json --global"] = ran(R"({"unlisted":{"current":"1.0.0","wanted":"2.0.0","latest":"2.0.0"}})", 1);
    site.replies["npm root"] = ran(site.dir.file("global") + "\n");
    site.replies["npm view fine version"] = ran("\"1.0.0\"");
    site.replies["lost"] = ran("", 1, "not found");
    site.replies["ws-tool"] = ran("ws v2.9.9");
    site.replies["fine"] = ran("", 0, "fine 1.0.0");
    const Json report = site.audit();
    LAPILLI_CHECK_EQ(report["summary"]["globalPackages"], 2);
    LAPILLI_CHECK_EQ(report["globalCli"][0]["status"], "current");
    LAPILLI_CHECK_EQ(report["globalCli"][0]["source"], "npm-global");
    LAPILLI_CHECK_EQ(report["globalCli"][1]["status"], "missing");
    LAPILLI_CHECK_EQ(report["globalCli"][2]["status"], "outdated");
    LAPILLI_CHECK_EQ(report["updates"].size(), std::size_t{1});
    LAPILLI_CHECK_EQ(report["updates"][0]["packageName"], "ws");
    LAPILLI_CHECK(has_issue(report, "required_cli_missing"));
}

LAPILLI_TEST("package-audit: only npm's own words for a repository on GitHub count, and the config is checked") {
    using package_audit::github_repository;
    LAPILLI_CHECK_EQ(github_repository("github:o/r").value_or(""), "o/r");
    LAPILLI_CHECK_EQ(github_repository("git@github.com:o/r.git").value_or(""), "o/r");
    LAPILLI_CHECK_EQ(github_repository(json_of(R"({"url":"git+ssh://git@github.com/o/r.git"})")).value_or(""), "o/r");
    LAPILLI_CHECK(!github_repository("https://example.invalid/o/r").has_value());
    LAPILLI_CHECK(!github_repository("o/r").has_value());
    const auto refused = [](const std::string& cli) {
        try {
            Json config = Json::object();
            config["package_audit"]["global_cli"] = Json::array({json_of(cli)});
            (void)package_audit::parse_config(config);
        } catch (const std::exception&) {
            return true;
        }
        return false;
    };
    LAPILLI_CHECK(refused(R"({"id":"a","command":"a & b","npm_package":"a"})"));
    LAPILLI_CHECK(refused(R"({"id":"a","command":"a"})"));
    LAPILLI_CHECK(!refused(R"({"id":"a","command":"a","npm_package":"a"})"));
}
