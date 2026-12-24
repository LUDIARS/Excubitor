// Domain: compute
#include "colab/cli.hpp"

#include "colab/files.hpp"
#include "common/json_fields.hpp"
#include "common/node_path.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>

#ifndef _WIN32
#include <pwd.h>
#include <unistd.h>
#endif

namespace excubitor::colab {
namespace {

constexpr long long kCallMs = 15'000;
constexpr long long kAllocateMs = 90'000;
constexpr long long kDownloadMs = 45'000;
constexpr const char* kNoSessions = "[colab] No active sessions found on server.";

#ifndef _WIN32
/** Its settings file; the sign-in is the command's own and never read. */
bool update_check_is_off(const std::string& home) {
    try {
        const auto settings = lapilli::json::try_parse(read_bounded_file(home + "/.config/colab-cli/settings.json", 16 * 1024));
        return settings && fields::boolean(*settings, "enable_update_check") == false;
    } catch (const std::exception&) {
        return false;
    }
}
#endif

} // namespace

Signal Signal::within(long long now, long long ms) const {
    Signal shorter = *this;
    shorter.until = until ? std::min(*until, now + ms) : now + ms;
    return shorter;
}

#ifdef _WIN32
CommandResult run_colab(const Command&, long long) { return {}; }
#else
CommandResult run_colab(const Command& command, long long now) {
    const passwd* user = ::getpwuid(::getuid());
    if (user == nullptr || user->pw_uid == 0 || fields::text_or_empty(command.cli, "osUser") != user->pw_name) return {};
    const std::string name = user->pw_name;
    const std::string home = user->pw_dir;
    if (command.signal.aborted(now) || !update_check_is_off(home)) return {};
    lapilli::process::Spec spec;
    spec.argv.push_back(fields::text_or_empty(command.cli, "cliPath"));
    spec.argv.insert(spec.argv.end(), command.args.begin(), command.args.end());
    spec.cwd = lapilli::fs::from_utf8(command.cwd);
    spec.env_mode = lapilli::process::EnvMode::replace;
    spec.env = {{"HOME", home}, {"USER", name}, {"LOGNAME", name}, {"PATH", "/usr/bin:/bin"}, {"LANG", "en_US.UTF-8"}, {"NO_COLOR", "1"}};
    spec.timeout = std::chrono::milliseconds(command.signal.until ? std::max<long long>(1, *command.signal.until - now) : 0);
    spec.max_stdout = 256 * 1024;
    spec.max_stderr = 1024;
    spec.stderr_tail_only = true;
    spec.capture_stdout = command.capture;
    const auto run = lapilli::process::run(spec, command.signal.stop);
    CommandResult result;
    result.ok = run.ok();
    if (result.ok) result.stdout_text = lapilli::text::sanitize_utf8(run.out);
    result.stderr_seen = command.capture && !run.err.empty();
    return result;
}
#endif

std::optional<std::vector<SessionEntry>> parse_sessions(const std::string& output) {
    static const std::regex kLine(R"(\[([A-Za-z0-9?._-]+)\] (\S+) \| Hardware: .+ \| Shape: .+ \| Variant: \S+)");
    std::vector<SessionEntry> sessions;
    bool none = false;
    for (std::size_t start = 0; start <= output.size();) {
        const std::size_t end = std::min(output.find('\n', start), output.size());
        const std::string line = lapilli::text::js_trim(output.substr(start, end - start));
        start = end + 1;
        std::smatch match;
        if (std::regex_match(line, match, kLine)) sessions.push_back({match[1].str(), match[2].str()});
        else if (line.find("| Hardware:") != std::string::npos) return std::nullopt;
        none = none || line == kNoSessions;
    }
    // Either some, or the sentence that says there are none.
    if (sessions.empty() != none) return std::nullopt;
    return sessions;
}

bool Cli::ready(const Json& cli, const Signal& signal) const {
    Command command;
    command.cli = cli;
    command.cwd = fields::text_or_empty(cli, "jobRoot");
    command.args = {"--auth", "oauth2", "usage"};
    command.signal = signal.within(now_ms_(), kCallMs);
    return run_(command).ok;
}

CommandResult Cli::command(const Job& job, std::vector<std::string> args, const Signal& signal, std::optional<long long> timeout, bool capture) const {
    Command command;
    command.cli = job.state["cli"];
    command.cwd = fields::text_or_empty(command.cli, "jobRoot");
    command.args = {"--auth", "oauth2", "--config", node_path::join(job.folder(), "cli-sessions.json")};
    command.args.insert(command.args.end(), args.begin(), args.end());
    command.signal = timeout ? signal.within(now_ms_(), *timeout) : signal;
    command.capture = capture;
    return run_(command);
}

std::optional<std::vector<SessionEntry>> Cli::sessions(const Job& job, const Signal& signal) const {
    // After a failed sign-in the command may say that there are none: the account is asked first.
    if (!ready(job.state["cli"], signal)) return std::nullopt;
    const auto result = command(job, {"sessions"}, signal, kCallMs, true);
    return result.ok && !result.stderr_seen ? parse_sessions(result.stdout_text) : std::nullopt;
}

std::string Cli::named_endpoint(const Job& job, const std::vector<SessionEntry>& sessions) {
    std::string endpoint;
    int found = 0;
    for (const auto& entry : sessions) {
        if (entry.name != job.session()) continue;
        endpoint = entry.endpoint;
        ++found;
    }
    return found == 1 ? endpoint : std::string();
}

bool Cli::allocate(const Job& job, const Signal& signal) const {
    return command(job, {"new", "-s", job.session(), "--gpu", fields::text_or_empty(job.state["request"], "gpu")}, signal, kAllocateMs).ok;
}

bool Cli::execute(const Job& job, const std::string& program, const Signal& signal) const {
    Json context = Json::object();
    context["attemptId"] = job.state["request"]["idempotencyKey"];
    context["sourceRevision"] = job.state["request"]["sourceRevision"];
    context["uploads"] = Json::object();
    return command(job, {"exec", "-s", job.session(), "-f", program, "--env", "CC_CLOUD_INPUT=" + lapilli::json::stringify(context), "--timeout", "0"}, signal, std::nullopt).ok;
}

bool Cli::download(const Job& job, const std::string& name, const std::string& file, const Signal& signal) const {
    return command(job, {"download", "-s", job.session(), "content/" + name, file}, signal, kDownloadMs).ok;
}

void Cli::stop(const Job& job, const Signal& signal) const { (void)command(job, {"stop", "-s", job.session()}, signal, kCallMs); }

} // namespace excubitor::colab
