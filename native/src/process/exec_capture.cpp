// Domain: service-startup
// @spec Excubitor の C++ 移行 (native/) / 段3の分け方
#include "process/exec_capture.hpp"

#include "process/git_lock_recovery.hpp"
#include "process/shell_run.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#ifdef _WIN32
#include "common/env.hpp"
#include "common/node_path.hpp"

#include <array>
#include <filesystem>
#endif

namespace excubitor::process {
namespace {

ExecResult capture(const lapilli::process::Spec& spec, const std::string& command, const std::atomic<bool>* cancel) {
    const auto run = lapilli::process::run(spec, cancel);
    ExecResult result;
    result.stdout_text = lapilli::text::sanitize_utf8(run.out);
    result.stderr_text = lapilli::text::sanitize_utf8(run.err);
    if (run.spawn_error) result.stderr_text = "spawn " + command + " " + run.spawn_error->errno_name;
    else if (run.timed_out) result.stderr_text += "\n[timeout]";
    else if (!run.cancelled && !run.output_overflow && run.signal == 0) result.code = run.exit_code;
    result.ok = result.code == 0;
    return result;
}

lapilli::process::Spec spec_for(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                                std::chrono::milliseconds timeout) {
    lapilli::process::Spec spec;
    spec.argv.push_back(command);
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    spec.cwd = lapilli::fs::from_utf8(cwd);
    spec.timeout = timeout;
    spec.max_stdout = 64u << 20;
    if (is_git_command(command)) spec.env.emplace_back("GIT_OPTIONAL_LOCKS", "0");
    return spec;
}

#ifdef _WIN32
bool git_is_redirected() {
    static constexpr std::array<const char*, 13> kOverrides = {
        "GIT_DIR", "GIT_COMMON_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_NAMESPACE", "GIT_CEILING_DIRECTORIES",
        "GIT_DISCOVERY_ACROSS_FILESYSTEM", "GIT_CONFIG", "GIT_CONFIG_COUNT", "GIT_CONFIG_PARAMETERS", "GIT_CONFIG_GLOBAL",
        "GIT_CONFIG_SYSTEM", "GIT_CONFIG_NOSYSTEM"};
    for (const char* name : kOverrides) {
        if (env::get(name)) return true;
    }
    return false;
}

/** Structor uses shared scratch paths: one call at a time, with a small environment. */
ExecResult run_structor(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                        std::chrono::milliseconds timeout) {
    static std::atomic<bool> running{false};
    if (running.exchange(true)) return {false, std::nullopt, "", "another recovery is in progress"};
    auto spec = spec_for(command, args, cwd, timeout);
    spec.env_mode = lapilli::process::EnvMode::replace;
    for (const char* name : {"LOCALAPPDATA", "Path", "SystemRoot", "windir", "TEMP", "TMP", "USERPROFILE"}) {
        if (const auto value = env::get(name)) spec.env.emplace_back(name, *value);
    }
    const auto run = lapilli::process::run(spec);
    running = false;
    if (run.spawn_error) return {false, std::nullopt, "", "could not start Structor (" + run.spawn_error->errno_name + ")"};
    if (run.timed_out) return {false, std::nullopt, "", "Structor timed out"};
    if (run.exit_code < 0) return {false, std::nullopt, "", "Structor terminated without an exit code"};
    return {run.exit_code == 0, run.exit_code, lapilli::text::sanitize_utf8(run.out), lapilli::text::sanitize_utf8(run.err)};
}
#endif

} // namespace

bool is_git_command(const std::string& command) {
    const auto slash = command.find_last_of("/\\");
    const std::string name = lapilli::text::ascii_lower(slash == std::string::npos ? command : command.substr(slash + 1));
    return name == "git" || name == "git.exe";
}

ExecResult exec_capture(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                        std::chrono::milliseconds timeout, bool shell, const std::atomic<bool>* cancel) {
    if (shell || lapilli::process::is_shell_script_name(command)) {
        std::string line = command;
        for (const auto& arg : args) line += " " + arg;
        const auto result = run_shell(line, cwd, timeout);
        return {result.ok, result.code, result.stdout_text, result.stderr_text};
    }
#ifdef _WIN32
    const std::string directory = node_path::resolve(cwd);
    const auto failure = capture(spec_for(command, args, directory, timeout), command, cancel);
    if (failure.ok || !is_git_command(command) || git_is_redirected()) return failure;
    GitLockDeps deps;
    deps.run = [&command, cancel](const std::string& program, const std::vector<std::string>& arguments, const std::string& where,
                          std::chrono::milliseconds limit) {
        return program == command ? capture(spec_for(program, arguments, where, limit), program, cancel) : run_structor(program, arguments, where, limit);
    };
    deps.is_file = [](const std::string& path) {
        std::error_code ec;
        return std::filesystem::is_regular_file(std::filesystem::symlink_status(lapilli::fs::from_utf8(path), ec));
    };
    deps.structor = structor_executable(env::get("LOCALAPPDATA"));
    return recover_git_lock(command, args, directory, failure, deps);
#else
    return capture(spec_for(command, args, cwd, timeout), command, cancel);
#endif
}

std::optional<std::string> safe_exec(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                                     std::chrono::milliseconds timeout, const std::atomic<bool>* cancel) {
    auto result = exec_capture(command, args, cwd, timeout, false, cancel);
    if (!result.ok) return std::nullopt;
    return std::move(result.stdout_text);
}

} // namespace excubitor::process
