// Domain: update
// Stage 3d-3a: the daily update's parts. schedule.test.ts, store.test.ts and transaction.test.ts
// transcribed, plus the repository walk, prepare / assertExpected and the build plan over a fake
// command runner.
#include "common/number_text.hpp"
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"

#include "daily/daily_command.hpp"
#include "daily/daily_repositories.hpp"
#include "daily/daily_store.hpp"
#include "daily/daily_transaction.hpp"
#include "db/excubitor_schema.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace dl = excubitor::daily;
namespace db = excubitor::db;
using lapilli::Json;
using namespace std::chrono_literals;

namespace {

std::chrono::system_clock::time_point at(const std::string& iso) {
    // "YYYY-MM-DDTHH:MM:SSZ"
    const int year = excubitor::require_integer<int>(iso.substr(0, 4));
    const unsigned month = static_cast<unsigned>(excubitor::require_integer<int>(iso.substr(5, 2)));
    const unsigned day = static_cast<unsigned>(excubitor::require_integer<int>(iso.substr(8, 2)));
    const auto date = std::chrono::sys_days{std::chrono::year{year} / std::chrono::month{month} / std::chrono::day{day}};
    return date + std::chrono::hours{excubitor::require_integer<int>(iso.substr(11, 2))} + std::chrono::minutes{excubitor::require_integer<int>(iso.substr(14, 2))};
}

std::string throws(const std::function<void()>& action) {
    try {
        action();
    } catch (const std::exception& error) {
        return error.what();
    }
    return "";
}

struct Fixture {
    Json services = lapilli::json::parse(
        R"([{"code":"running","runtime":"node","cwd":"/repo"},{"code":"stopped","runtime":"node","cwd":"/repo"}])");
    Json run = dl::new_daily_run("run", "2026-10-06", "2026-10-05T21:00:00Z");
    std::vector<Json> snapshots;
    std::vector<std::string> starts;
    std::vector<std::string> stops;
    std::vector<std::string> commands;
    int builds = 0;
    int build_failures = 0;
    int asserts = 0;
    int assert_fail_at = -1;
    int prepares = 0;
    int wait_failures = 0;
    std::string prepared_after = "new";
    std::function<void()> on_stop = [] {};

    dl::DailyTransaction transaction() {
        dl::DailyTransactionDeps deps;
        deps.runtime.catalog = [this] { return Json{{"services", services}}; };
        deps.runtime.running = [](const Json& service) { return service["code"] == "running"; };
        deps.runtime.start = [this](const Json& service) { starts.push_back(service["code"].get<std::string>()); };
        deps.runtime.stop = [this](const Json& service) {
            on_stop();
            stops.push_back(service["code"].get<std::string>());
        };
        deps.runtime.healthy = [](const Json&) { return true; };
        deps.command = [this](const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                              std::chrono::milliseconds, bool) {
            std::string line = command;
            for (const auto& arg : args) line += " " + arg;
            commands.push_back(line + " @" + cwd);
            return std::string();
        };
        deps.build = [this](const std::string&, const Json&) {
            ++builds;
            if (build_failures > 0) {
                --build_failures;
                throw std::runtime_error("failed");
            }
        };
        deps.prepare = [this](const std::string&) {
            ++prepares;
            return dl::PreparedRepository{"main", "old", prepared_after};
        };
        deps.assert_expected = [this](const std::string&, const std::string&, const std::vector<std::string>&) {
            if (asserts++ == assert_fail_at) throw std::runtime_error("external edit");
        };
        deps.save = [this](const Json& value) { snapshots.push_back(value); };
        deps.wait_healthy = [this](const std::vector<Json>&) {
            if (wait_failures != 0) {
                if (wait_failures > 0) --wait_failures;
                throw std::runtime_error(wait_failures < 0 ? "both versions fail" : "startup failed");
            }
        };
        return dl::DailyTransaction(deps);
    }

    std::vector<std::string> statuses() const {
        std::vector<std::string> out;
        for (const auto& event : run["events"]) out.push_back(event["status"].get<std::string>());
        return out;
    }
};

std::string joined(const std::vector<std::string>& items) {
    std::string out;
    for (const auto& item : items) out += (out.empty() ? "" : ",") + item;
    return out;
}

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        path = std::filesystem::temp_directory_path() / ("excubitor-daily-" + lapilli::crypto::random_hex(8));
        std::filesystem::create_directories(path);
        path = std::filesystem::canonical(path);
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    [[nodiscard]] std::string str() const { return lapilli::fs::to_utf8(path); }
    void write(const std::string& relative, const std::string& text) const {
        const auto file = path / lapilli::fs::from_utf8(relative);
        std::filesystem::create_directories(file.parent_path());
        std::ofstream(file, std::ios::binary) << text;
    }
};

} // namespace

LAPILLI_TEST("schedule: disabled, the morning window and the DST hour") {
    dl::DailySettings settings{true, "06:00", "Asia/Tokyo"};
    LAPILLI_CHECK(!dl::due_daily_date({false, "06:00", "Asia/Tokyo"}, at("2026-10-05T21:00:00Z")));
    LAPILLI_CHECK(!dl::due_daily_date(settings, at("2026-10-05T20:59:00Z")));
    LAPILLI_CHECK(!dl::due_daily_date(settings, at("2026-10-05T22:00:00Z")));
    LAPILLI_CHECK_EQ(dl::due_daily_date(settings, at("2026-10-05T21:10:00Z")).value_or(""), std::string("2026-10-06"));
    dl::DailySettings dst{true, "01:00", "America/New_York"};
    LAPILLI_CHECK_EQ(dl::due_daily_date(dst, at("2026-11-01T05:30:00Z")).value_or(""), std::string("2026-11-01"));
    LAPILLI_CHECK_EQ(dl::due_daily_date(dst, at("2026-11-01T06:30:00Z")).value_or(""), std::string("2026-11-01"));
}

LAPILLI_TEST("settings: strict parse of time, zone and keys") {
    const auto parsed = dl::parse_daily_settings(Json{{"enabled", true}, {"time", "06:00"}, {"timezone", "Asia/Tokyo"}});
    LAPILLI_CHECK(parsed.enabled);
    LAPILLI_CHECK_EQ(lapilli::json::stringify(dl::daily_settings_json(parsed)),
                     std::string(R"({"enabled":true,"time":"06:00","timezone":"Asia/Tokyo"})"));
    LAPILLI_CHECK(!throws([] { dl::parse_daily_settings(Json{{"enabled", true}, {"time", "06:00"}, {"timezone", "Not/AZone"}}); }).empty());
    LAPILLI_CHECK(!throws([] { dl::parse_daily_settings(Json{{"enabled", true}, {"time", "24:00"}, {"timezone", "Asia/Tokyo"}}); }).empty());
    LAPILLI_CHECK(!throws([] { dl::parse_daily_settings(Json{{"enabled", true}, {"time", "6:00"}, {"timezone", "Asia/Tokyo"}}); }).empty());
    LAPILLI_CHECK(!throws([] {
        dl::parse_daily_settings(Json{{"enabled", true}, {"time", "06:00"}, {"timezone", "Asia/Tokyo"}, {"extra", true}});
    }).empty());
    LAPILLI_CHECK(!dl::default_timezone().empty());
}

LAPILLI_TEST("store: disabled by default, manual updates, the day key and federation operations") {
    db::Database database(":memory:", true);
    db::ensure_excubitor_schema(database);
    dl::DailyStore store(database);
    LAPILLI_CHECK(!store.read_settings().enabled);
    store.save_settings({true, "05:30", "Asia/Tokyo"});
    LAPILLI_CHECK_EQ(store.read_settings().time, std::string("05:30"));

    database.run("INSERT INTO daily_manual_updates(id) VALUES('manual')");
    LAPILLI_CHECK(!store.begin_run("2026-10-06", "r1", "t"));
    store.clear_manual_updates();
    auto run = store.begin_run("2026-10-06", "r1", "t");
    LAPILLI_CHECK(run.has_value());
    LAPILLI_CHECK(store.active_run().has_value());
    LAPILLI_CHECK(!store.begin_run("2026-10-07", "r2", "t"));
    (*run)["status"] = "succeeded";
    store.save_run(*run);
    LAPILLI_CHECK(!store.active_run());
    LAPILLI_CHECK(!store.begin_run("2026-10-06", "r3", "t"));
    database.run("INSERT INTO federation_operations(id,requested_by,target_kind,action,source,status,created_at) "
                 "VALUES('op','local','excubitor','deploy','origin','restarting',0)");
    LAPILLI_CHECK(!store.begin_run("2026-10-07", "r4", "t"));
    database.run("UPDATE federation_operations SET status='succeeded'");
    const auto next = store.begin_run("2026-10-07", "r5", "t");
    LAPILLI_CHECK(next.has_value());
    LAPILLI_CHECK_EQ(lapilli::json::stringify(*next),
                     std::string(R"({"id":"r5","day":"2026-10-07","startedAt":"t","finishedAt":null,"status":"running",)"
                                 R"("checkpoint":null,"events":[],"notification":null})"));
}

LAPILLI_TEST("transaction: an unchanged repository is not rebuilt or restarted") {
    Fixture f;
    f.prepared_after = "old";
    f.transaction().update({"/repo", f.services}, f.run);
    LAPILLI_CHECK_EQ(f.builds, 0);
    LAPILLI_CHECK(f.stops.empty());
    LAPILLI_CHECK_EQ(joined(f.statuses()), std::string("unchanged"));
}

LAPILLI_TEST("transaction: the old definitions are saved before stopping; only running services restart") {
    Fixture f;
    f.on_stop = [&f] { LAPILLI_CHECK_EQ(f.snapshots.at(0)["checkpoint"]["running"], Json::array({"running"})); };
    f.transaction().update({"/repo", f.services}, f.run);
    LAPILLI_CHECK_EQ(joined(f.starts), std::string("running"));
    LAPILLI_CHECK_EQ(f.builds, 1);
    LAPILLI_CHECK(f.run["checkpoint"].is_null());
    LAPILLI_CHECK_EQ(joined(f.statuses()), std::string("updated"));
    LAPILLI_CHECK_EQ(f.commands.at(0), std::string("git merge --ff-only new @/repo"));
    LAPILLI_CHECK_EQ(f.commands.at(1), std::string("git submodule sync --recursive @/repo"));
}

LAPILLI_TEST("transaction: a failed start restores the old commit, dependencies and service") {
    Fixture f;
    f.wait_failures = 1;
    f.transaction().update({"/repo", f.services}, f.run);
    LAPILLI_CHECK(std::find(f.commands.begin(), f.commands.end(), "git reset --keep old @/repo") != f.commands.end());
    LAPILLI_CHECK_EQ(f.builds, 2);
    LAPILLI_CHECK_EQ(joined(f.starts), std::string("running,running"));
    LAPILLI_CHECK_EQ(joined(f.statuses()), std::string("update-failed,rolled-back"));
    LAPILLI_CHECK(f.run["checkpoint"].is_null());
}

LAPILLI_TEST("transaction: the recovery evidence stays when even the old version fails") {
    Fixture f;
    f.wait_failures = -1;
    LAPILLI_CHECK_EQ(throws([&] { f.transaction().update({"/repo", f.services}, f.run); }), std::string("both versions fail"));
    LAPILLI_CHECK_EQ(f.run["checkpoint"]["phase"], Json("rollback"));
    LAPILLI_CHECK_EQ(f.run["checkpoint"]["before"], Json("old"));
}

LAPILLI_TEST("transaction: edits made during a build are not discarded") {
    Fixture f;
    f.build_failures = 1;
    f.assert_fail_at = 1;
    LAPILLI_CHECK_EQ(throws([&] { f.transaction().update({"/repo", f.services}, f.run); }), std::string("external edit"));
    for (const auto& command : f.commands) LAPILLI_CHECK(command.find("reset") == std::string::npos);
}

LAPILLI_TEST("transaction: a journal left between stop and merge is recovered without a new pull") {
    Fixture f;
    f.run["checkpoint"] = Json{{"path", "/repo"}, {"branch", "main"}, {"before", "old"}, {"after", "new"},
                               {"services", f.services}, {"running", Json::array({"running"})}, {"phase", "stopping"}};
    f.transaction().rollback(f.run);
    LAPILLI_CHECK_EQ(f.prepares, 0);
    LAPILLI_CHECK_EQ(joined(f.starts), std::string("running"));
    LAPILLI_CHECK(f.run["checkpoint"].is_null());
}

LAPILLI_TEST("transaction: a moved or vanished service fails the update") {
    Fixture f;
    const Json original = f.services;
    auto transaction = f.transaction();
    f.services[0]["cwd"] = "/elsewhere";  // the catalog after the merge
    transaction.update({"/repo", original}, f.run);
    LAPILLI_CHECK_EQ(f.run["events"][0]["detail"], Json("service deployment location changed: running"));
    LAPILLI_CHECK_EQ(joined(f.statuses()), std::string("update-failed,rolled-back"));

    Fixture g;
    const Json listed = g.services;
    auto vanished = g.transaction();
    g.services.erase(0);
    vanished.update({"/repo", listed}, g.run);
    LAPILLI_CHECK_EQ(g.run["events"][0]["detail"], Json("updated service unavailable: running"));
}

LAPILLI_TEST("waitDailyHealthy: three healthy rounds in a row, else it gives up") {
    int calls = 0;
    dl::DailyRuntime runtime;
    runtime.healthy = [&calls](const Json&) { return ++calls != 2; };
    auto clock = std::chrono::steady_clock::time_point{};
    dl::WaitHealthyOptions options;
    options.sleep = [&clock](std::chrono::milliseconds gap) { clock += gap; };
    options.now = [&clock] { return clock; };
    dl::wait_daily_healthy({Json::object()}, runtime, options);
    LAPILLI_CHECK_EQ(calls, 5);
    runtime.healthy = [](const Json&) { return false; };
    LAPILLI_CHECK_EQ(throws([&] { dl::wait_daily_healthy({Json::object()}, runtime, options); }),
                     std::string("startup health verification failed"));
}

LAPILLI_TEST("repositories: the checkouts under the root, their services, Excubitor last") {
    TempDir root;
    root.write("Alpha/.git/HEAD", "x");
    root.write("Excubitor/.git/HEAD", "x");
    root.write("beta/.git/HEAD", "x");
    root.write("NoGit/readme", "x");
    root.write(".hidden/.git/HEAD", "x");
    root.write("Linked/.git", "gitdir: elsewhere");
    const std::string base = root.str();
    const auto sep = std::string(1, static_cast<char>(std::filesystem::path::preferred_separator));
    const Json services = Json::array({
        Json{{"code", "a"}, {"cwd", base + sep + "Alpha" + sep + "server"}},
        Json{{"code", "ex"}, {"cwd", base + sep + "Excubitor"}},
        Json{{"code", "dc"}, {"compose_file", base + sep + "beta" + sep + "docker-compose.yml"}},
        Json{{"code", "outside"}, {"cwd", base + sep + "AlphaBeta"}},
    });
    const auto repositories = dl::daily_repositories(base, services, base + sep + "Excubitor");
    std::vector<std::string> names;
    for (const auto& repository : repositories) {
        std::string codes;
        for (const auto& service : repository.services) codes += service["code"].get<std::string>();
        names.push_back(lapilli::fs::to_utf8(lapilli::fs::from_utf8(repository.path).filename()) + ":" + codes);
    }
    LAPILLI_CHECK_EQ(joined(names), std::string("Alpha:a,beta:dc,Excubitor:ex"));
    LAPILLI_CHECK(dl::contains_path(base, base));
    LAPILLI_CHECK(!dl::contains_path(base + sep + "Alpha", base + sep + "AlphaBeta"));
}

LAPILLI_TEST("prepare and assertExpected: the git conversation and its refusals") {
    std::map<std::string, std::string> answers{
        {"status --porcelain --untracked-files=normal --ignore-submodules=none", ""},
        {"symbolic-ref --short HEAD", "main"},
        {"rev-parse HEAD", "aaa"},
        {"config --get branch.main.remote", "origin"},
        {"fetch --quiet -- origin", ""},
        {"rev-parse @{upstream}", "bbb"},
        {"merge-base --is-ancestor aaa bbb", ""},
        {"status --porcelain --untracked-files=normal --ignore-submodules=all", ""},
    };
    std::vector<std::string> seen;
    bool diverged = false;
    const dl::DailyCommand command = [&](const std::string& program, const std::vector<std::string>& args, const std::string&,
                                         std::chrono::milliseconds, bool) -> std::string {
        std::string key;
        for (const auto& arg : args) key += (key.empty() ? "" : " ") + arg;
        seen.push_back(program + " " + key);
        if (diverged && args.at(0) == "merge-base") throw std::runtime_error("git: exit 1");
        const auto found = answers.find(key);
        return found == answers.end() ? std::string() : found->second;
    };
    const auto prepared = dl::prepare_repository("/repo", command);
    LAPILLI_CHECK_EQ(prepared.branch + prepared.before + prepared.after, std::string("mainaaabbb"));
    diverged = true;
    LAPILLI_CHECK_EQ(throws([&] { dl::prepare_repository("/repo", command); }),
                     std::string("Local commits are ahead of or diverged from upstream; skipped without overwriting"));
    diverged = false;
    answers["config --get branch.main.remote"] = ".";
    LAPILLI_CHECK_EQ(throws([&] { dl::prepare_repository("/repo", command); }), std::string("no remote tracking branch"));
    answers["status --porcelain --untracked-files=normal --ignore-submodules=none"] = " M file";
    LAPILLI_CHECK_EQ(throws([&] { dl::prepare_repository("/repo", command); }), std::string("local changes: skipped without overwriting"));

    dl::assert_expected_repository("/repo", "main", {"aaa"}, command);
    LAPILLI_CHECK(seen.back().find("submodule foreach --quiet --recursive") != std::string::npos);
    LAPILLI_CHECK_EQ(throws([&] { dl::assert_expected_repository("/repo", "dev", {"aaa"}, command); }), std::string("branch changed externally"));
    LAPILLI_CHECK_EQ(throws([&] { dl::assert_expected_repository("/repo", "main", {"zzz"}, command); }), std::string("HEAD changed externally"));
    answers["status --porcelain --untracked-files=normal --ignore-submodules=all"] = "?? new";
    LAPILLI_CHECK_EQ(throws([&] { dl::assert_expected_repository("/repo", "main", {"aaa"}, command); }),
                     std::string("local changes: recovery will not overwrite them"));
}

LAPILLI_TEST("build: installs, build commands once per folder, compose builds and build scripts") {
    TempDir repo;
    repo.write("package.json", R"({"scripts":{"build":"tsc"}})");
    repo.write("package-lock.json", "{}");
    repo.write("frontend/package.json", R"({"scripts":{}})");
    repo.write("server/package.json", R"({"scripts":{"build":"vite build"}})");
    const std::string base = repo.str();
    const auto sep = std::string(1, static_cast<char>(std::filesystem::path::preferred_separator));
    const Json services = Json::array({
        Json{{"code", "a"}, {"cwd", base + sep + "server"}, {"build_command", "make all"}},
        Json{{"code", "b"}, {"cwd", base + sep + "server"}, {"build_command", "make all"}},
        Json{{"code", "dc"}, {"runtime", "docker-compose"}, {"compose_file", base + sep + "dc.yml"}, {"services", Json::array({"web"})}},
    });
    std::vector<std::string> calls;
    const dl::DailyCommand command = [&](const std::string& program, const std::vector<std::string>& args, const std::string& cwd,
                                         std::chrono::milliseconds, bool shell) -> std::string {
        std::string line = program;
        for (const auto& arg : args) line += " " + arg;
        std::string where = cwd == base ? "." : lapilli::fs::to_utf8(lapilli::fs::from_utf8(cwd).filename());
        calls.push_back(line + " @" + where + (shell ? " (shell)" : ""));
        return std::string();
    };
    dl::build_daily_repository(base, services, command);
    LAPILLI_CHECK_EQ(joined(calls),
                     std::string("npm ci --include=dev --no-audit --no-fund @. (shell),"
                                 "npm install --include=dev --no-audit --no-fund --package-lock=false @server (shell),"
                                 "npm install --include=dev --no-audit --no-fund --package-lock=false @frontend (shell),"
                                 "make all @server (shell),"
                                 "docker compose -f " + base + sep + "dc.yml build web @.,"
                                 "npm run build @. (shell),"
                                 "npm run build @server (shell)"));
    const Json escaped = Json::array({Json{{"code", "x"}, {"cwd", "/somewhere/else"}}});
    LAPILLI_CHECK_EQ(throws([&] { dl::build_daily_repository(base, escaped, command); }), std::string("build directory escaped repository"));
}

LAPILLI_TEST("command: output tail and the real runner's failures") {
    LAPILLI_CHECK_EQ(dl::command_output("  hello \n"), std::string("hello"));
    LAPILLI_CHECK_EQ(dl::command_output(std::string(20000, 'a') + "end").size(), std::size_t{16384});
    TempDir dir;
    LAPILLI_CHECK_EQ(throws([&] { dl::daily_command("excubitor-no-such-program", {}, dir.str(), 5000ms, false); }),
                     std::string("excubitor-no-such-program: could not start"));
    LAPILLI_CHECK_EQ(dl::daily_command("git", {"--version"}, dir.str(), 30000ms, false).rfind("git version", 0), std::size_t{0});
    LAPILLI_CHECK_EQ(throws([&] { dl::daily_command("git", {"rev-parse", "HEAD"}, dir.str(), 30000ms, false); }), std::string("git: exit 128"));
}
