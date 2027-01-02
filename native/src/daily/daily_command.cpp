// Domain: update
#include "daily/daily_command.hpp"

#include "process/shell_run.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>

#include <stdexcept>

namespace excubitor::daily {
namespace {

constexpr std::size_t kOutputTail = 16384;

bool is_git(const std::string& command) {
    const auto slash = command.find_last_of("/\\");
    std::string name = slash == std::string::npos ? command : command.substr(slash + 1);
    for (auto& c : name) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return name == "git" || name == "git.exe";
}

} // namespace

std::string command_output(const std::string& output) {
    std::string tail = output.size() > kOutputTail ? output.substr(output.size() - kOutputTail) : output;
    const char* space = " \t\r\n\v\f";
    const auto begin = tail.find_first_not_of(space);
    if (begin == std::string::npos) return {};
    return tail.substr(begin, tail.find_last_not_of(space) - begin + 1);
}

std::string daily_command(const std::string& command, const std::vector<std::string>& args, const std::string& cwd,
                          std::chrono::milliseconds timeout, bool shell) {
    if (shell) {
        std::string line = command;
        for (const auto& arg : args) line += " " + arg;
        const auto started = std::chrono::steady_clock::now();
        const auto result = process::run_shell(line, cwd, timeout);
        if (result.ok) return command_output(result.stdout_text);
        if (!result.code) {
            // run_shell reports a deadline and a start failure alike (no exit code); the clock tells them apart.
            const bool timed_out = std::chrono::steady_clock::now() - started >= timeout;
            throw std::runtime_error(command + ": " + (timed_out ? "timed out" : "could not start"));
        }
        throw std::runtime_error(command + ": exit " + std::to_string(*result.code));
    }
    lapilli::process::Spec spec;
    spec.argv.push_back(command);
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    spec.cwd = lapilli::fs::from_utf8(cwd);
    if (is_git(command)) spec.env.emplace_back("GIT_OPTIONAL_LOCKS", "0");
    spec.timeout = timeout;
    spec.max_stdout = 64u << 20;
    spec.stderr_tail_only = true;
    spec.max_stderr = 1024;
    const auto result = lapilli::process::run(spec);
    if (result.spawn_error) throw std::runtime_error(command + ": could not start");
    if (result.timed_out) throw std::runtime_error(command + ": timed out");
    if (result.exit_code != 0) {
        throw std::runtime_error(command + ": exit " + (result.signal != 0 ? std::string("null") : std::to_string(result.exit_code)));
    }
    return command_output(result.out);
}

} // namespace excubitor::daily
