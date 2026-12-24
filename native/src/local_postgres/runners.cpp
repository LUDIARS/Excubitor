// Domain: local-postgres
// @spec 管制の PC の Postgres
#include "local_postgres/runners.hpp"

#include "common/node_path.hpp"
#include "local_postgres/cluster.hpp"
#include "local_postgres/credentials.hpp"
#include "local_postgres/roles.hpp"

#include <lapilli/text.hpp>

#include <algorithm>
#include <regex>
#include <stdexcept>

namespace excubitor::local_postgres {
namespace {

constexpr const char* kPassword = "PG_LOCAL_LAUNCH_PASSWORD";
constexpr const char* kScript = "PG_LOCAL_LAUNCH_SCRIPT";
constexpr std::size_t kKept = 16'384;

std::string exit_text(const process::ChildExit& exit) { return exit.code ? std::to_string(*exit.code) : "null"; }

/** The last three lines of what initdb printed. */
std::string last_lines(const std::string& text) {
    auto lines = lapilli::text::split(lapilli::text::js_trim(text), '\n');
    for (auto& line : lines) {
        if (line.ends_with('\r')) line.pop_back();
    }
    if (lines.size() > 3) lines.erase(lines.begin(), lines.end() - 3);
    return lapilli::text::js_join(lines, " / ");
}

} // namespace

std::function<void(std::string_view)> Collector::sink() {
    return [this](std::string_view bytes) {
        if (text_.size() < kKept) text_ += bytes;
    };
}

lapilli::process::EnvList program_env(const env::Reader& env) {
    lapilli::process::EnvList picked;
    for (const char* name : {"SystemRoot", "SYSTEMROOT", "windir", "PATH", "Path", "TEMP", "TMP", "LOCALAPPDATA", "USERPROFILE", "HOME", "ComSpec"}) {
        const auto value = env.get(name);
        // On Windows a name is the same in capitals.
        const bool known = lapilli::process::env_get(picked, name).has_value();
        if (value && !known) picked.emplace_back(name, *value);
    }
    return picked;
}

void run_initdb(const RunnerContext& context, const std::string& data_dir, const std::string& password) {
    Collector output;
    secret_launcher::LaunchOptions launch;
    launch.name = context.launcher_name + "-initdb";
    launch.secrets = {{kPassword, password}};
    launch.files = {{"pwfile", "", [](const auto& secrets) { return secrets.at(kPassword) + "\n"; }}};
    launch.command = node_path::join(context.bin_dir, "initdb.exe");
    launch.args = [&data_dir](const auto& paths) { return initdb_args(data_dir, paths.at("pwfile"), kSuperuser); };
    launch.env = program_env(*context.env);
    launch.secret_dir = context.secret_dir;
    launch.out = launch.err = output.sink();
    const auto exit = secret_launcher::run_once(launch);
    if (exit.code != 0) throw std::runtime_error("initdb failed (exit " + exit_text(exit) + "): " + last_lines(output.text()));
}

void run_psql_script(const RunnerContext& context, const PsqlScript& psql) {
    Collector output;
    secret_launcher::LaunchOptions launch;
    launch.name = context.launcher_name + "-psql";
    launch.secrets = {{kPassword, psql.password}, {kScript, psql.script}};
    launch.files = {{"pgpass", ".conf", [&psql](const auto& secrets) { return pgpass_line(kSuperuser, secrets.at(kPassword), psql.port); }},
                    {"script", ".sql", [](const auto& secrets) { return secrets.at(kScript); }}};
    launch.command = node_path::join(context.bin_dir, "psql.exe");
    launch.args = [&psql](const auto& paths) {
        std::vector<std::string> args{"-h", "127.0.0.1", "-p", std::to_string(psql.port), "-U", kSuperuser, "-d", "postgres",
                                      "-X", "-q", "-w", "-v", "ON_ERROR_STOP=1", "-v", "VERBOSITY=sqlstate"};
        if (psql.single_transaction) args.emplace_back("-1");
        args.emplace_back("-f");
        args.push_back(paths.at("script"));
        return args;
    };
    launch.extra_env = [](const auto& paths) { return lapilli::process::EnvList{{"PGPASSFILE", paths.at("pgpass")}, {"PGCONNECT_TIMEOUT", "10"}}; };
    launch.env = program_env(*context.env);
    launch.secret_dir = context.secret_dir;
    launch.out = launch.err = output.sink();
    const auto exit = secret_launcher::run_once(launch);
    if (exit.code != 0) throw std::runtime_error("psql failed (exit " + exit_text(exit) + "): " + sqlstate_only(output.text()));
}

std::string sqlstate_only(const std::string& text) {
    static const std::regex kState(R"(ERROR:\s+([0-9A-Z]{5})\b)");
    static const std::regex kPasswordFailed("password authentication failed", std::regex::icase);
    static const std::regex kNoConnection("connection.*(refused|failed)|could not connect", std::regex::icase);
    std::vector<std::string> states;
    for (std::sregex_iterator found(text.begin(), text.end(), kState), end; found != end; ++found) {
        if (std::find(states.begin(), states.end(), (*found)[1].str()) == states.end()) states.push_back((*found)[1].str());
    }
    if (!states.empty()) return "SQLSTATE " + lapilli::text::js_join(states, ", ");
    if (std::regex_search(text, kPasswordFailed)) return "password authentication failed";
    if (std::regex_search(text, kNoConnection)) return "could not connect";
    return "see psql exit code";
}

} // namespace excubitor::local_postgres
