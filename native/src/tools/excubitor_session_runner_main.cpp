// Domain: session-run
// excubitor-session-runner: runs one attempt of the session-run ledger (Concordia) and ends (spec/feature/session-runner.md).
//   excubitor-session-runner --config <runner.json>     the order comes as one line of JSON on stdin
// It writes one line to stdout: {"state":"accepted"} before it asks the ledger, or {"state":"refused","reason":"..."} (exit 3) when
// it has done nothing. Then it goes on by itself; what started it need not stay. Its log goes to stderr.
// Exit: 0 the ledger or the worker Cc has the result, 1 a person has to look, 2 wrong use, 3 refused, 4 the ledger did not permit it.
#include "common/env.hpp"
#include "common/file_digest.hpp"
#include "session_run/branch_door.hpp"
#include "session_run/cc_client.hpp"
#include "session_run/runner.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>

#ifdef _WIN32
#include <windows.h>
#else
#include <csignal>
#endif

#include <atomic>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace run = excubitor::session_run;
using std::chrono::milliseconds;

std::atomic<bool> g_stopping{false};

#ifdef _WIN32
BOOL WINAPI on_console_event(DWORD) {
    g_stopping = true;
    return TRUE;
}
#else
void on_signal(int) { g_stopping = true; }
#endif

constexpr std::size_t kMaxOrder = 64u << 10;
constexpr std::size_t kMaxConfig = 1u << 20;

void say(const lapilli::Json& line) {
    std::fprintf(stdout, "%s\n", lapilli::json::stringify(line).c_str());
    std::fflush(stdout);
}
int refuse(const char* reason, const std::string& detail) {
    std::fprintf(stderr, "excubitor-session-runner: %s: %s\n", reason, detail.c_str());
    say(lapilli::Json{{"state", "refused"}, {"reason", reason}});
    return 3;
}

template <class Clock>
milliseconds now() {
    return std::chrono::duration_cast<milliseconds>(Clock::now().time_since_epoch());
}

std::string read_order() {
    std::string line;
    for (int c = std::getchar(); c != EOF && c != '\n' && line.size() <= kMaxOrder; c = std::getchar()) line.push_back(static_cast<char>(c));
    return line;
}

int run_order(const std::string& config_path) {
    run::Config config;
    try {
        config = run::parse_config(lapilli::fs::read_file_or_throw(lapilli::fs::from_utf8(config_path), kMaxConfig));
    } catch (const std::exception& error) {
        return refuse("config_unusable", error.what());
    }
    run::Order order;
    try {
        order = run::parse_order(read_order());
    } catch (const run::PlanError& error) {
        return refuse("order_unusable", error.what());
    }
    if (!run::can_count_processes()) return refuse("system_unsupported", "what a product leaves behind cannot be counted here");
    const auto* product = run::find_product(config, order);
    if (product == nullptr) return refuse("product_not_listed", "this PC's list has no such service, operation and profile");
    std::string sha256;
    // The number is long and names nothing on this PC; its hash is enough to find the file again.
    const auto short_name = lapilli::crypto::sha256_hex(order.attempt_id).substr(0, 16);
    std::string log_file;
    std::string files_dir;
    try {
        sha256 = excubitor::file_sha256(product->executable);
        if (!config.log_dir.empty()) {
            const auto folder = lapilli::fs::from_utf8(config.log_dir);
            std::filesystem::create_directories(folder);
            log_file = lapilli::fs::to_posix(folder / (short_name + ".log"));
        }
    } catch (const std::exception& error) {
        return refuse("product_unreadable", error.what());
    }
    if (!product->files_dir.empty()) {
        const auto folder = lapilli::fs::from_utf8(product->files_dir);
        std::error_code failed;
        std::filesystem::create_directories(folder, failed);
        // A folder that is there already belongs to another run of the same attempt.
        if (failed || !std::filesystem::create_directory(folder / short_name, failed)) return refuse("files_folder_unusable", "the folder for this attempt's files cannot be made anew");
        files_dir = lapilli::fs::to_posix(folder / short_name);
    }

    run::RunnerPorts ports;
    run::RunnerSettings settings;
    std::unique_ptr<run::BranchWriter> branches;
    std::optional<run::BranchDoor> door;
    if (config.run_branch) {
        branches = run::git_branches(*config.run_branch);
        door.emplace(*branches, order.attempt_id, files_dir, now<std::chrono::steady_clock>, [](milliseconds time) { std::this_thread::sleep_for(time); });
        settings.report_every = config.run_branch->report_every;
        settings.last_retry = std::chrono::seconds(10);
    }
    ports.post = [&config, &door](const std::string& path, const std::string& bearer, const std::string& body) {
        if (door) return door->post(path, bearer, body);
        return config.worker_endpoint.empty() ? run::post_to_cc(config.cc_url, path, bearer, body) : run::post_to_worker(config.worker_endpoint, path, bearer, body);
    };
    ports.health = run::see_health;
    ports.start = run::start_product;
    ports.digest = excubitor::file_sha256;
    // What was asked is not left lying about. Its folder is new, like the one for the files.
    struct TextFolder {
        std::filesystem::path path;
        ~TextFolder() {
            std::error_code failed;
            if (!path.empty()) std::filesystem::remove_all(path, failed);
        }
    } texts;
    if (!product->input_dir.empty()) {
        ports.keep_text = [&texts, &short_name, product](const std::string& name, const std::string& text) {
            if (texts.path.empty()) {
                const auto folder = lapilli::fs::from_utf8(product->input_dir);
                std::filesystem::create_directories(folder);
                if (!std::filesystem::create_directory(folder / short_name)) throw std::runtime_error("the folder for this attempt's input is there already");
                texts.path = folder / short_name;
                std::filesystem::permissions(texts.path, std::filesystem::perms::owner_all);
            }
            const auto file = texts.path / (name + ".txt");
            lapilli::fs::write_file(file, text);
            return lapilli::fs::to_posix(file);
        };
    }
    ports.wall_clock = now<std::chrono::system_clock>;
    ports.steady_clock = now<std::chrono::steady_clock>;
    ports.sleep = [](milliseconds time) { std::this_thread::sleep_for(time); };
    ports.stopping = [] { return g_stopping.load(); };
    ports.log = [&short_name](const std::string& line) { std::fprintf(stderr, "[%s] %s\n", short_name.c_str(), line.c_str()); };

    say(lapilli::Json{{"state", "accepted"}});
    // Whoever reads it may go now; a later write must not end the runner.
#ifdef _WIN32
    FILE* reopened = nullptr;
    if (freopen_s(&reopened, "NUL", "w", stdout) != 0) return 1;
#else
    if (std::freopen("/dev/null", "w", stdout) == nullptr) return 1;
#endif
    switch (run::run_attempt(order, *product, sha256, log_file, lapilli::process::current_environment(), ports, settings, files_dir)) {
        case run::RunnerEnd::recorded: return 0;
        case run::RunnerEnd::not_recorded: return 1;
        case run::RunnerEnd::not_granted: return 4;
    }
    return 1;
}

int run_with(const std::vector<std::string>& args) {
    if (args.size() != 2 || args[0] != "--config") {
        std::fprintf(stderr, "usage: excubitor-session-runner --config <runner.json>\n");
        return 2;
    }
#ifdef _WIN32
    SetConsoleCtrlHandler(on_console_event, TRUE);
#else
    for (const int signal : {SIGINT, SIGTERM, SIGHUP}) std::signal(signal, on_signal);
    std::signal(SIGPIPE, SIG_IGN);
#endif
    try {
        return run_order(args[1]);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "excubitor-session-runner: %s\n", error.what());
        return 1;
    }
}

} // namespace

#ifdef _WIN32
int wmain(int argc, wchar_t** argv) {
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) args.push_back(excubitor::env::narrow(argv[i]));
    return run_with(args);
}
#else
int main(int argc, char** argv) { return run_with({argv + 1, argv + argc}); }
#endif
