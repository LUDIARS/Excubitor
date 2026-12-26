// Domain: auto-fix
#include "auto_fix/claude_cli.hpp"

#include "supervisor/emergency.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/one_shot.hpp>
#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::auto_fix {

CliRun run_claude(const std::string& prompt, const std::string& cwd, const std::atomic<bool>* cancel) {
    namespace one_shot = lapilli::one_shot;
    const auto cli = supervisor::default_claude_cli_deps();
    auto env = lapilli::process::current_environment();
    env.erase(std::remove_if(env.begin(), env.end(),
                             [](const auto& entry) { return lapilli::text::ascii_lower(entry.first) == "claude_code_git_bash_path"; }),
              env.end());
    env.emplace_back("CLAUDE_CODE_GIT_BASH_PATH", cli.bash_path);

    CliRun result;
    one_shot::Launch launch;
    try {
        one_shot::PrepareOptions prepare;
        prepare.policy = one_shot::Policy::allow_node_entry;
        prepare.env = std::move(env);
        launch = one_shot::prepare(cli.cli, {"-p"}, prepare);
    } catch (const one_shot::ResolutionError& error) {
        result.stderr_text = std::string("spawn error: ") + error.what();
        return result;
    }
    one_shot::RunOptions options;
    options.cwd = lapilli::fs::from_utf8(cwd);
    options.timeout = std::chrono::minutes(10);
    options.max_stdout = 64u << 20;
    const auto run = one_shot::run(launch, prompt, options, cancel);
    result.stdout_text = lapilli::text::sanitize_utf8(run.out);
    result.stderr_text = lapilli::text::sanitize_utf8(run.err);
    if (run.spawn_error) result.stderr_text += "\nspawn error: spawn " + launch.file + " " + run.spawn_error->errno_name;
    else if (run.timed_out) result.stderr_text += "\n[timeout]";
    else if (!run.cancelled && !run.output_overflow && run.signal == 0) result.exit_code = run.exit_code;
    return result;
}

} // namespace excubitor::auto_fix
