// Domain: service-startup
// runtime native: a service that is its own executable, started directly. The exec path (relative to
// cwd or absolute), the preflight's refusal of what cannot start without a shell, the launch plan,
// the ownership record (extra.executable) and the ownership check after a restart and on port adoption.
#include "lapilli/crypto.hpp"
#include "lapilli/test/check.hpp"

#include "db/sqlite.hpp"
#include "db/excubitor_schema.hpp"
#include "process/instances.hpp"
#include "process/launch_plan.hpp"
#include "process/native_exec.hpp"
#include "process/port_rules.hpp"
#include "process/reconcile.hpp"
#include "supervisor/launch.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>

#include <filesystem>
#include <fstream>
#include <string>

#ifdef _WIN32
#include <windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace pr = excubitor::process;
namespace sv = excubitor::supervisor;
namespace db = excubitor::db;
using lapilli::Json;

namespace {

struct TempDir {
    std::filesystem::path path;
    TempDir() {
        path = std::filesystem::temp_directory_path() / ("excubitor-native-rt-" + lapilli::crypto::random_hex(8));
        std::filesystem::create_directories(path / "bin");
    }
    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
    [[nodiscard]] std::string str() const { return lapilli::fs::to_utf8(path); }
    std::string file(const std::string& relative, const std::string& content) const {
        const auto full = path / lapilli::fs::from_utf8(relative);
        std::ofstream(full, std::ios::binary) << content;
#ifndef _WIN32
        ::chmod(full.c_str(), 0755);
#endif
        return lapilli::fs::to_utf8(full);
    }
};

#ifdef _WIN32
const char* kProgram = "bin/conflux.exe";
#else
const char* kProgram = "bin/conflux";
#endif

std::string self_executable() {
#ifdef _WIN32
    wchar_t buffer[MAX_PATH];
    const DWORD length = GetModuleFileNameW(nullptr, buffer, MAX_PATH);
    return lapilli::fs::to_utf8(std::filesystem::path(std::wstring(buffer, length)));
#else
    return lapilli::fs::to_utf8(std::filesystem::read_symlink("/proc/self/exe"));
#endif
}

long long self_pid() {
#ifdef _WIN32
    return static_cast<long long>(GetCurrentProcessId());
#else
    return static_cast<long long>(::getpid());
#endif
}

Json native_service(const std::string& cwd, const std::string& exec) {
    return Json{{"code", "conflux"}, {"name", "Conflux"}, {"runtime", "native"}, {"cwd", cwd}, {"exec", exec},
                {"exec_args", Json::array({"--port", "7676"})}, {"port", 7676}};
}

} // namespace

LAPILLI_TEST("native: native is a local process runtime, and exec resolves against cwd") {
    LAPILLI_CHECK(pr::is_local_process_runtime("native"));
    TempDir dir;
    const std::string relative = pr::resolve_native_exec(dir.str(), kProgram);
    LAPILLI_CHECK(pr::same_executable_path(relative, dir.str() + "/" + kProgram));
    const std::string absolute = dir.str() + "/" + kProgram;
    LAPILLI_CHECK(pr::same_executable_path(pr::resolve_native_exec("/elsewhere", absolute), absolute));
    LAPILLI_CHECK(pr::same_executable_path(pr::resolve_native_exec(dir.str(), "./bin/../bin/x"), dir.str() + "/bin/x"));
    LAPILLI_CHECK(!pr::native_exec_of(Json{{"runtime", "native"}, {"exec", "bin/x"}}));
    LAPILLI_CHECK(!pr::native_exec_of(Json{{"runtime", "native"}, {"cwd", dir.str()}}));
}

LAPILLI_TEST("native: what cannot start without a shell is a configuration error") {
    TempDir dir;
    const std::string program = dir.file(kProgram, "\x7f" "ELF / MZ");
    LAPILLI_CHECK(!pr::native_exec_problem(program));
    const std::string missing = dir.str() + "/bin/none";
    LAPILLI_CHECK_EQ(pr::native_exec_problem(missing).value_or(""), "exec が存在しない: " + missing);
    const std::string folder = dir.str() + "/bin";
    LAPILLI_CHECK_EQ(pr::native_exec_problem(folder).value_or(""), "exec がディレクトリ: " + folder);
    for (const char* script : {"bin/start.cmd", "bin/start.bat", "bin/start.sh", "bin/start.ps1"}) {
        const std::string path = dir.file(script, "echo hi");
        LAPILLI_CHECK_EQ(pr::native_exec_problem(path).value_or(""), "exec がスクリプト (runtime native は shell を使わない): " + path);
    }
#ifdef _WIN32
    const std::string bare = dir.file("bin/conflux", "MZ");
    LAPILLI_CHECK_EQ(pr::native_exec_problem(bare).value_or(""), "exec が実行ファイル (.exe) ではない: " + bare);
#else
    const std::string shebang = dir.file("bin/run", "#!/bin/sh\necho hi\n");
    LAPILLI_CHECK_EQ(pr::native_exec_problem(shebang).value_or(""), "exec がスクリプト (runtime native は shell を使わない): " + shebang);
#endif
}

LAPILLI_TEST("native: the launch plan runs exec with exec_args, never the start_script") {
    TempDir dir;
    Json service = native_service(dir.str(), kProgram);
    service["start_script"] = dir.str() + "/start.bat";
    service["command"] = "node ignored.js";
    const pr::LaunchPlan plan = pr::plan_launch(service);
    LAPILLI_CHECK(pr::same_executable_path(plan.command, dir.str() + "/" + kProgram));
    LAPILLI_CHECK_EQ(plan.args.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(plan.args[0], std::string("--port"));
    LAPILLI_CHECK_EQ(plan.cwd.value_or(""), dir.str());
    std::string why;
    try {
        pr::plan_launch(Json{{"code", "x"}, {"runtime", "native"}, {"cwd", dir.str()}});
    } catch (const std::exception& error) {
        why = error.what();
    }
    LAPILLI_CHECK_EQ(why, std::string("service x has no exec"));
}

LAPILLI_TEST("native: the preflight reports a missing exec and a script") {
    TempDir dir;
    sv::PreflightDeps deps;
    deps.exists = [](const std::string& path) {
        std::error_code ec;
        return std::filesystem::exists(lapilli::fs::from_utf8(path), ec);
    };
    deps.inject_env = [](const Json&) { return pr::EnvList{}; };
    Json service = native_service(dir.str(), kProgram);
    const std::string expected = pr::resolve_native_exec(dir.str(), kProgram);
    LAPILLI_CHECK_EQ(sv::preflight_failure(service, deps).value_or(""), "exec が存在しない: " + expected);
    dir.file(kProgram, "binary");
    LAPILLI_CHECK(!sv::preflight_failure(service, deps));
    service["exec"] = "bin/run.cmd";
    dir.file("bin/run.cmd", "@echo off");
    LAPILLI_CHECK(sv::preflight_failure(service, deps).value_or("").rfind("exec がスクリプト", 0) == 0);
    service.erase("exec");
    LAPILLI_CHECK_EQ(sv::preflight_failure(service, deps).value_or(""), std::string("exec が未設定"));
}

LAPILLI_TEST("native: the ownership record keeps the executable next to the rest of extra") {
    db::Database database(":memory:", true);
    db::ensure_excubitor_schema(database);
    database.run("INSERT INTO services (id, code, name, catalog_snapshot) VALUES ('s1', 'conflux', 'Conflux', '{}')");
    database.run("INSERT INTO service_instances (id, service_id, state, pid, started_at, extra) VALUES ('i1', 's1', 'running', 42, 1000, '{\"note\":1}')");
    pr::record_instance_executable(database, "conflux", std::string("D:/LUDIARS/Conflux/bin/conflux.exe"));
    auto rows = pr::reconcile_candidates(database);
    LAPILLI_CHECK_EQ(rows.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(rows[0].executable.value_or(""), std::string("D:/LUDIARS/Conflux/bin/conflux.exe"));
    LAPILLI_CHECK_EQ(lapilli::json::parse(db::as_text(database.all("SELECT extra FROM service_instances")[0][0]).value_or(""))["note"], Json(1));
    pr::record_instance_executable(database, "conflux", std::nullopt);
    rows = pr::reconcile_candidates(database);
    LAPILLI_CHECK(!rows[0].executable);
}

LAPILLI_TEST("native: ownership needs the declared executable, and the recorded one when there is a record") {
    const std::string self = self_executable();
    const auto live = pr::process_executable_path(self_pid());
    LAPILLI_CHECK(live.has_value());
    LAPILLI_CHECK(pr::same_executable_path(*live, self));
    const auto parent = lapilli::fs::from_utf8(self).parent_path();
    const Json service = native_service(lapilli::fs::to_utf8(parent), lapilli::fs::to_utf8(lapilli::fs::from_utf8(self).filename()));
    const auto executable = [](long long pid) { return pr::process_executable_path(pid); };
    LAPILLI_CHECK(pr::native_owner_matches(service, self_pid(), std::nullopt, executable));
    LAPILLI_CHECK(pr::native_owner_matches(service, self_pid(), self, executable));
    LAPILLI_CHECK(!pr::native_owner_matches(service, self_pid(), std::string("C:/other/conflux.exe"), executable));
    const Json elsewhere = native_service(lapilli::fs::to_utf8(parent), "other.exe");
    LAPILLI_CHECK(!pr::native_owner_matches(elsewhere, self_pid(), std::nullopt, executable));
    LAPILLI_CHECK(!pr::native_owner_matches(service, self_pid(), std::nullopt, [](long long) { return std::optional<std::string>(); }));
    LAPILLI_CHECK(pr::native_owner_matches(Json{{"runtime", "node"}}, self_pid(), std::string("x"), executable));
}

LAPILLI_TEST("native: a declared port is adopted only when its listener runs the declared executable") {
    const Json catalog = Json{{"services", Json::array({native_service("D:/LUDIARS/Conflux", kProgram)})}};
    const std::string declared = pr::resolve_native_exec("D:/LUDIARS/Conflux", kProgram);
    std::string running = "D:/LUDIARS/Custos/node.exe";
    std::vector<std::string> persisted;
    pr::PortAdoptionDeps deps;
    deps.listeners = [] {
        pr::PortListener listener;
        listener.port = 7676;
        listener.pids = {500};
        return std::vector<pr::PortListener>{listener};
    };
    deps.is_alive = [](long long) { return true; };
    deps.identity = [](long long pid) { return std::optional<pr::Identity>(pr::Identity{pid, 1234}); };
    deps.adopt = [](const std::string&, const pr::Identity&) {};
    deps.managed = [](const std::string&) { return false; };
    deps.pid_managed = [](long long) { return false; };
    deps.persist = [](const std::string&, const pr::Identity&) {};
    deps.executable = [&running](long long) { return std::optional<std::string>(running); };
    deps.persist_executable = [&persisted](const std::string& code, const std::string& path) { persisted.push_back(code + "=" + path); };
    pr::ReconcileResult result;
    pr::adopt_declared_port_owners(catalog, {"conflux"}, result, deps);
    LAPILLI_CHECK(result.adopted_by_port.empty());
    running = declared;
    pr::adopt_declared_port_owners(catalog, {"conflux"}, result, deps);
    LAPILLI_CHECK_EQ(result.adopted_by_port.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(persisted.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(persisted[0], "conflux=" + declared);
}
