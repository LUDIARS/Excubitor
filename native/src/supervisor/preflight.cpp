// Domain: launch
#include "supervisor/preflight.hpp"

#include "common/json_fields.hpp"
#include "process/native_exec.hpp"
#include "process/port_rules.hpp"
#include "process/startup_env.hpp"

#include <algorithm>
#include <set>

namespace excubitor::supervisor {
namespace {

bool needs_working_directory(const std::string& runtime) {
    return process::is_local_process_runtime(runtime) && runtime != "app";
}

void check_paths(const Json& service, const PreflightDeps& deps, std::vector<PreflightCheck>& checks) {
    const std::string runtime = fields::text_or_empty(service, "runtime");
    const auto exists = [&](const std::string& path) { return deps.exists && deps.exists(path); };
    const std::string cwd = fields::text_or_empty(service, "cwd");
    if (needs_working_directory(runtime)) {
        const std::string script = fields::text_or_empty(service, "start_script");
        if (!script.empty()) {
            if (exists(script)) checks.push_back({"start_script", "ok", script});
            else checks.push_back({"start_script", "fail", "start_script が存在しない: " + script});
        }
        if (cwd.empty() && script.empty()) checks.push_back({"cwd", "fail", "cwd が未設定"});
        else if (!cwd.empty()) {
            if (exists(cwd)) checks.push_back({"cwd", "ok", cwd});
            else checks.push_back({"cwd", "fail", "cwd が存在しない: " + cwd});
        }
    }
    if (runtime == "native") {
        const std::string exec = fields::text_or_empty(service, "exec");
        if (exec.empty()) checks.push_back({"exec", "fail", "exec が未設定"});
        else {
            const std::string path = process::native_exec_of(service).value_or(exec);
            const auto problem = deps.native_exec ? deps.native_exec(path) : process::native_exec_problem(path);
            checks.push_back({"exec", problem ? "fail" : "ok", problem.value_or(path)});
        }
    }
    if (runtime == "docker-compose") {
        const std::string file = fields::text_or_empty(service, "compose_file");
        if (file.empty()) checks.push_back({"compose_file", "fail", "compose_file が未設定"});
        else if (!exists(file)) checks.push_back({"compose_file", "fail", "compose_file が存在しない: " + file});
        else checks.push_back({"compose_file", "ok", file});
    }
}

void check_vault_env(const Json& service, const PreflightDeps& deps, ServicePreflight& result) {
    try {
        if (!deps.inject_env) throw std::runtime_error("resolveInjectEnv is not available");
        const process::EnvList env = deps.inject_env(service);
        const auto required = process::required_env_keys(service, deps.infisical ? deps.infisical(service) : std::nullopt);
        const auto missing = process::missing_env_keys(required, [&env](const std::string& name) { return process::lookup_env(env, name); });
        result.checks.push_back({"vault", "ok", "Vault-only environment resolved"});
        if (missing.empty()) result.checks.push_back({"env", "ok", std::to_string(required.size()) + " required env present"});
        else {
            std::string joined;
            for (const auto& key : missing) joined += (joined.empty() ? "" : ", ") + key;
            result.checks.push_back({"env", "fail", "missing required env: " + joined});
        }
        result.injected_keys = env.size();
    } catch (const std::exception& error) {
        result.checks.push_back({"vault", "fail", error.what()});
    }
}

} // namespace

ServicePreflight preflight_service(const Json& service, const PreflightDeps& deps) {
    ServicePreflight result;
    result.code = fields::text_or_empty(service, "code");
    result.name = fields::text_or_empty(service, "name");
    check_paths(service, deps, result.checks);
    if (fields::is_true(service, "disabled")) result.checks.push_back({"disabled", "fail", "disabled in catalog"});
    check_vault_env(service, deps, result);
    result.ready = std::none_of(result.checks.begin(), result.checks.end(), [](const auto& check) { return check.status == "fail"; });
    return result;
}

std::vector<PreflightCheck> preflight_ports(const Json& service, const std::vector<process::PortListener>& listeners) {
    std::vector<PreflightCheck> checks;
    const auto own = process::listeners_for_service(service, listeners);
    for (const auto& port : process::managed_ports_for_service(service)) {
        const std::string label = port.role + " :" + std::to_string(port.port);
        const auto found = std::find_if(own.begin(), own.end(), [&port](const auto& listener) { return listener.port == port.port; });
        if (found == own.end()) {
            checks.push_back({"port", "ok", label + " free"});
            continue;
        }
        std::string who;
        for (const auto& name : found->process_names) who += (who.empty() ? "" : ",") + name;
        if (found->process_names.empty()) {
            for (const auto pid : found->pids) who += (who.empty() ? "" : ",") + std::to_string(pid);
            who = "pid " + who;
        }
        checks.push_back({"port", "warn", label + " already in use (" + who + ")"});
    }
    return checks;
}

std::optional<std::string> preflight_failure(const Json& service, const PreflightDeps& deps) {
    for (const auto& check : preflight_service(service, deps).checks) {
        if (check.status == "fail") return check.detail;
    }
    return std::nullopt;
}

std::vector<ServicePreflight> run_preflight(const Json& services, const std::vector<std::string>& codes, const PreflightDeps& deps,
                                            const std::vector<process::PortListener>& listeners) {
    const std::set<std::string> want(codes.begin(), codes.end());
    std::vector<ServicePreflight> report;
    for (const Json& service : services) {
        if (want.count(fields::text_or_empty(service, "code")) == 0) continue;
        auto result = preflight_service(service, deps);
        for (auto& check : preflight_ports(service, listeners)) result.checks.push_back(std::move(check));
        report.push_back(std::move(result));
    }
    return report;
}

Json preflight_report_json(const std::vector<ServicePreflight>& report) {
    Json services = Json::array();
    bool ok = true;
    for (const auto& item : report) {
        ok = ok && item.ready;
        Json checks = Json::array();
        for (const auto& check : item.checks) checks.push_back(Json{{"kind", check.kind}, {"status", check.status}, {"detail", check.detail}});
        services.push_back(Json{{"code", item.code}, {"name", item.name}, {"ready", item.ready}, {"injectedKeys", item.injected_keys}, {"checks", checks}});
    }
    // identityPresent and needsIdentity are kept for older readers; Vault needs no identity.
    return Json{{"ok", ok}, {"identityPresent", false}, {"needsIdentity", false}, {"services", services}};
}

} // namespace excubitor::supervisor
