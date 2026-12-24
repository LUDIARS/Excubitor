// Domain: garnet-app
#include "garnet/server.hpp"

#include "common/node_path.hpp"
#include "local_postgres/archive.hpp"
#include "local_postgres/runners.hpp"
#include "secret_launcher/private_dir.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/json.hpp>
#include <lapilli/text.hpp>

#include <filesystem>
#include <sstream>
#include <stdexcept>

namespace excubitor::garnet {
namespace {

using secret_launcher::run_system_tool;

/** GarnetServer.exe wherever it runs (Windows). */
std::vector<ProcessInfo> garnet_processes() {
#ifdef _WIN32
    const std::string script =
        "@(Get-CimInstance Win32_Process -Filter \"Name='GarnetServer.exe'\" | ForEach-Object { [pscustomobject]@{ pid = $_.ProcessId; executable = "
        "\"$($_.ExecutablePath)\"; command = \"$($_.CommandLine)\" } }) | ConvertTo-Json -Compress";
    const std::string out = lapilli::text::js_trim(run_system_tool("WindowsPowerShell\\v1.0\\powershell.exe", {"-NoProfile", "-NonInteractive", "-Command", script}));
    if (out.empty()) return {};
    lapilli::Json found = lapilli::json::parse(out);
    if (!found.is_array()) found = lapilli::Json::array({found});
    std::vector<ProcessInfo> processes;
    for (const auto& item : found) processes.push_back({item["pid"].get<long long>(), item["executable"].get<std::string>(), item["command"].get<std::string>()});
    return processes;
#else
    return {};
#endif
}

/** Garnet runs from memory only. Names are told, contents never read. */
void assert_work_dir_empty(const std::string& dir) {
    std::string names;
    int count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(lapilli::fs::from_utf8(dir))) {
        if (++count <= 5) names += (count == 1 ? "" : ", ") + lapilli::fs::to_utf8(entry.path().filename());
    }
    if (count > 0) throw std::runtime_error("the garnet-app working folder is not empty (" + names + (count > 5 ? ", ..." : "") + "); Garnet must not write data to disk");
}

} // namespace

Paths paths(const Instance& instance, const env::Reader& env) {
    const auto root_of = [&env](const Instance& one) {
        return env.get(one.root_env).value_or(node_path::join(secret_launcher::local_app_data(env), "LUDIARS/" + one.code));
    };
    const std::string shared = root_of(app());
    Paths paths;
    paths.root = root_of(instance);
    paths.garnet_dir = node_path::join(shared, "bin/" + local_postgres::garnet_release().id);
    paths.executable = node_path::join(paths.garnet_dir, "net10.0/GarnetServer.exe");
    paths.runtime_dir = node_path::join(shared, "bin/" + local_postgres::dotnet_release().id);
    paths.work_dir = node_path::join(paths.root, "work");
    return paths;
}

bool is_installed(const Paths& paths) {
    return local_postgres::is_installed(paths.runtime_dir, local_postgres::dotnet_release()) && local_postgres::is_installed(paths.garnet_dir, local_postgres::garnet_release());
}

std::vector<std::string> server_args(int port, const std::string& acl_file, const std::string& work_dir) {
    if (port < 1 || port > 65535) throw std::runtime_error("the port must come from the catalog (garnet-app)");
    // Never one that writes data, runs scripts or loads code (--aof, --storage-tier, --recover, --lua, ...).
    return {"--bind", "127.0.0.1", "--port", std::to_string(port),
            // What goes over it is dropped, never written out. Garnet itself would take 16g.
            "--memory", "256m", "--index", "32m", "--index-max-size", "128m",
            "--auth", "Acl", "--acl-file", acl_file,
            "--checkpointdir", work_dir,
            // Expired keys leave the memory after a minute at most.
            "--expired-key-deletion-scan-freq", "60", "--expired-object-collection-freq", "60",
            "--logger-level", "Warning"};
}

bool is_orphan(const ProcessInfo& process, const std::string& executable, int port) {
    const auto same = [](const std::string& a, const std::string& b) { return lapilli::text::ascii_iequals(node_path::resolve(a), node_path::resolve(b)); };
    if (process.executable.empty() || !same(process.executable, executable)) return false;
    std::istringstream words(process.command_line);
    for (std::string word; words >> word;) {
        if (word == "--port") return (words >> word) && word == std::to_string(port);
    }
    return false;
}

std::unique_ptr<secret_launcher::Service> start(const Instance& instance, const StartOptions& options) {
    const Paths own = paths(instance, *options.env);
    if (!is_installed(own)) throw std::runtime_error("Garnet is not installed; run `npm run garnet-app -- install` first");
    secret_launcher::ensure_private_dir(own.work_dir);
    assert_work_dir_empty(own.work_dir);
    for (const auto& process : garnet_processes()) {
        if (is_orphan(process, own.executable, options.port)) (void)run_system_tool("taskkill.exe", {"/PID", std::to_string(process.pid), "/T", "/F"});
    }
    secret_launcher::LaunchOptions launch;
    launch.name = instance.code;
    launch.secrets = {{instance.hashes_entry, options.env->get(instance.hashes_entry).value_or("")}};
    launch.files = {{"acl", ".acl", [&instance](const auto& secrets) { return render_acl(instance, secrets.at(instance.hashes_entry)); }}};
    launch.command = own.executable;
    launch.args = [&](const auto& files) { return server_args(options.port, files.at("acl"), own.work_dir); };
    // It finds the pinned runtime, never one of the machine.
    launch.extra_env = [&own](const auto&) {
        return lapilli::process::EnvList{{"DOTNET_ROOT", own.runtime_dir}, {"DOTNET_ROOT_X64", own.runtime_dir}, {"DOTNET_MULTILEVEL_LOOKUP", "0"}};
    };
    launch.env = local_postgres::program_env(*options.env);
    launch.cwd = own.work_dir;
    launch.out = options.out;
    launch.err = options.err;
    launch.secret_dir = options.secret_dir;
    secret_launcher::ServiceOptions service;
    service.ready = secret_launcher::tcp_ready(options.port);
    return secret_launcher::start_service(launch, service);
}

} // namespace excubitor::garnet
