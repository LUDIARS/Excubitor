// Domain: local-postgres
#include "local_postgres/windows_service.hpp"

#include "secret_launcher/private_dir.hpp"

#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <array>
#include <regex>
#include <stdexcept>

namespace excubitor::local_postgres {
namespace {

constexpr int kNoSuchService = 1060;
constexpr int kAlreadyRunning = 1056;
constexpr int kNotStarted = 1062;

const std::string kAccount = std::string("NT SERVICE\\") + kServiceName;

void check_sid(const std::string& sid, const char* error) {
    static const std::regex kSid("S-1-[0-9-]+");
    if (!std::regex_match(sid, kSid)) throw std::runtime_error(error);
}

struct ScResult {
    int code = 1;
    std::string out;
};
ScResult sc(const std::vector<std::string>& arguments) {
    lapilli::process::Spec spec;
    spec.argv = {secret_launcher::system32("sc.exe")};
    spec.argv.insert(spec.argv.end(), arguments.begin(), arguments.end());
    const auto run = lapilli::process::run(spec);
    return {run.spawn_error ? 1 : run.exit_code, run.out};
}

} // namespace

std::string parse_service_state(const std::string& output) {
    static const std::regex kState(R"(\s*STATE\s*:\s*([1-7])\b.*)");
    static const std::array<const char*, 7> kNames{"stopped", "start_pending", "stop_pending", "running", "continue_pending", "pause_pending", "paused"};
    for (const auto& line : lapilli::text::split(output, '\n')) {
        std::smatch match;
        const std::string text = lapilli::text::js_trim_end(line);
        if (std::regex_match(text, match, kState)) return kNames[static_cast<std::size_t>(match[1].str()[0] - '1')];
    }
    return {};
}

std::string grant_service_control(const std::string& sddl, const std::string& sid) {
    check_sid(sid, "invalid SID");
    const std::string entry = "(A;;LCRPWPLORC;;;" + sid + ")";
    std::string text = lapilli::text::js_trim(sddl);
    if (text.find(entry) != std::string::npos) return text;
    static const std::regex kList(R"(D:[A-Z]*(?:\([^)]*\))*)");
    std::smatch list;
    if (!std::regex_search(text, list, kList)) throw std::runtime_error("SDDL has no DACL");
    text.insert(static_cast<std::size_t>(list.position(0) + list.length(0)), entry);
    return text;
}

std::string query_service() {
    const auto result = sc({"query", kServiceName});
    if (result.code == kNoSuchService) return "missing";
    if (result.code != 0) throw std::runtime_error("sc query failed (exit " + std::to_string(result.code) + ")");
    const std::string state = parse_service_state(result.out);
    return state.empty() ? "unknown" : state;
}

void start_service() {
    const int code = sc({"start", kServiceName}).code;
    if (code != 0 && code != kAlreadyRunning) throw std::runtime_error("sc start failed (exit " + std::to_string(code) + ")");
}

void stop_service() {
    const int code = sc({"stop", kServiceName}).code;
    if (code != 0 && code != kNotStarted) throw std::runtime_error("sc stop failed (exit " + std::to_string(code) + ")");
}

std::vector<ProvisionStep> provision_plan(const ProvisionInput& input) {
    check_sid(input.worker_sid, "workerSid must be a SID");
    const std::string system = "*S-1-5-18";
    const std::string administrators = "*S-1-5-32-544";
    const std::string users = "*S-1-5-32-545";
    const std::string all = ":(OI)(CI)F";
    const std::string read = ":(OI)(CI)RX";
    std::vector<ProvisionStep> steps;
    if (!input.service_exists) {
        steps.push_back({"register the Windows service under its virtual account", input.pg_ctl,
                         {"register", "-N", kServiceName, "-U", kAccount, "-D", input.data_dir, "-S", "demand"}});
    }
    steps.push_back({"data folder: stop inheriting and grant only the service account, SYSTEM and Administrators", "icacls.exe",
                     {input.data_dir, "/inheritance:r", "/grant:r", kAccount + all, system + all, administrators + all, "/q"}});
    steps.push_back({"data folder: remove the worker user's own entries", "icacls.exe", {input.data_dir, "/remove:g", "*" + input.worker_sid, "/t", "/c", "/q"}});
    steps.push_back({"data folder: make Administrators the owner (an owner could change the ACL back)", "icacls.exe",
                     {input.data_dir, "/setowner", administrators, "/t", "/c", "/q"}});
    // The service runs what is there, so the worker must not be able to put something else in its place.
    steps.push_back({"binaries: read and execute for the service account, Users read only, owner Administrators", "icacls.exe",
                     {input.install_root, "/inheritance:r", "/grant:r", kAccount + read, users + read, system + all, administrators + all, "/q"}});
    steps.push_back({"binaries: remove the worker user's own entries", "icacls.exe", {input.install_root, "/remove:g", "*" + input.worker_sid, "/t", "/c", "/q"}});
    steps.push_back({"binaries: make Administrators the owner", "icacls.exe", {input.install_root, "/setowner", administrators, "/t", "/c", "/q"}});
    steps.push_back({"service rights: let the worker user query, start and stop the service", "sdset", {kServiceName, input.worker_sid}});
    return steps;
}

void provision(const std::vector<ProvisionStep>& steps, const std::function<void(const std::string& line)>& say) {
    using secret_launcher::run_system_tool;
    // The mandatory label of an elevated shell.
    if (run_system_tool("whoami.exe", {"/groups"}).find("S-1-16-12288") == std::string::npos) {
        throw std::runtime_error("run this from an elevated (administrator) shell, or use --dry-run");
    }
    for (const auto& step : steps) {
        say(step.label);
        if (step.command == "sdset") {
            const std::string current = run_system_tool("sc.exe", {"sdshow", step.args[0]});
            (void)run_system_tool("sc.exe", {"sdset", step.args[0], grant_service_control(current, step.args[1])});
        } else if (step.command == "icacls.exe") {
            (void)run_system_tool(step.command, step.args);
        } else {
            lapilli::process::Spec spec;
            spec.argv = {step.command};
            spec.argv.insert(spec.argv.end(), step.args.begin(), step.args.end());
            if (!lapilli::process::run(spec).ok()) throw std::runtime_error(step.label + " failed");
        }
    }
}

} // namespace excubitor::local_postgres
