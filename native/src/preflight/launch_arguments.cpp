// Domain: startup-preflight
#include "preflight/launch_arguments.hpp"

#include <algorithm>
#include <array>

namespace excubitor::preflight {
namespace {

using Kind = Entry::Kind;

/** Whether `list` has `argument`, also when its value is attached ("--run=x"). */
bool names_option(std::span<const std::string_view> list, std::string_view argument) {
    return std::ranges::find(list, argument.substr(0, argument.find('='))) != list.end();
}

Entry first_file(std::span<const std::string> args) {
    return args.empty() || args.front() == "-" ? Entry{} : Entry{Kind::file, args.front()};
}

Entry node_entry(std::span<const std::string> args) {
    static constexpr auto kInline =
        std::to_array<std::string_view>({"-e", "--eval", "-p", "--print", "-pe", "-c", "--check", "--test", "-i", "--interactive"});
    // The options of node 22 whose value may be the next argument; what follows is not the file.
    static constexpr auto kWithValue = std::to_array<std::string_view>({
        "-r", "--require", "--import", "--loader", "--experimental-loader", "-C", "--conditions", "--env-file",
        "--env-file-if-exists", "--title", "--input-type", "--experimental-default-type", "--disable-warning",
        "--unhandled-rejections", "--dns-result-order", "--diagnostic-dir", "--redirect-warnings", "--stack-trace-limit",
        "--max-http-header-size", "--max-old-space-size-percentage", "--v8-pool-size", "--secure-heap", "--secure-heap-min",
        "--openssl-config", "--tls-cipher-list", "--tls-keylog", "--icu-data-dir", "--use-largepages", "--disable-proto",
        "--inspect-port", "--debug-port", "--inspect-publish-uid", "--heapsnapshot-signal", "--heapsnapshot-near-heap-limit",
        "--cpu-prof-dir", "--cpu-prof-name", "--cpu-prof-interval", "--heap-prof-dir", "--heap-prof-name",
        "--heap-prof-interval", "--report-dir", "--report-directory", "--report-filename", "--report-signal",
        "--trace-event-categories", "--trace-event-file-pattern", "--trace-require-module", "--localstorage-file",
        "--snapshot-blob", "--build-snapshot-config", "--experimental-config-file", "--experimental-sea-config",
        "--allow-fs-read", "--allow-fs-write", "--security-revert", "--network-family-autoselection-attempt-timeout",
        "--watch-path", "--watch-kill-signal",
    });
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& argument = args[i];
        if (argument == "--") return first_file(args.subspan(i + 1));
        if (!argument.starts_with('-') || argument == "-") return first_file(args.subspan(i));
        if (argument.starts_with("--run=")) return {Kind::script, argument.substr(std::string_view("--run=").size())};
        if (argument == "--run") return i + 1 < args.size() ? Entry{Kind::script, args[i + 1]} : Entry{};
        if (names_option(kInline, argument)) return {};
        if (names_option(kWithValue, argument) && argument.find('=') == std::string::npos) ++i;
    }
    return {};
}

Entry python_entry(std::span<const std::string> args) {
    for (std::size_t i = 0; i < args.size(); ++i) {
        const std::string& argument = args[i];
        if (argument == "--") return first_file(args.subspan(i + 1));
        if (!argument.starts_with('-') || argument == "-") return first_file(args.subspan(i));
        if (argument.starts_with("--")) {
            if (argument == "--check-hash-based-pycs") ++i;
            continue;
        }
        // One-letter options may share a dash ("-um package"); c, m, W and X take the rest or the next argument.
        const auto taker = argument.find_first_of("cmWX", 1);
        if (taker == std::string::npos) continue;
        if (argument[taker] == 'c' || argument[taker] == 'm') return {};
        if (taker + 1 == argument.size()) ++i;
    }
    return {};
}

Entry package_entry(std::span<const std::string> args) {
    static constexpr auto kOtherPackage = std::to_array<std::string_view>(
        {"-w", "--workspace", "-ws", "--workspaces", "--prefix", "-C", "--dir", "-F", "--filter", "-r", "--recursive"});
    if (args.empty()) return {};
    const bool runs = args.front() == "run" || args.front() == "run-script";
    if (!runs && args.front() != "start") return {};
    // What follows "--" belongs to the script.
    const auto own = std::span(args.begin(), std::ranges::find(args, "--"));
    const std::string name = !runs ? "start" : own.size() > 1 ? own[1] : "";
    if (std::ranges::any_of(own, [](const std::string& argument) { return names_option(kOtherPackage, argument); })) {
        return {Kind::other_package, name.starts_with('-') ? "" : name};
    }
    // An option in between (`npm run --silent x`) is not read further; --if-present allows a missing script.
    if (name.starts_with('-') || std::ranges::find(own, "--if-present") != own.end()) return {};
    return {Kind::script, name};
}

} // namespace

Entry launch_entry(std::string_view program, std::span<const std::string> args) {
    if (program == "node") return node_entry(args);
    if (program.starts_with("python") || program == "py") return python_entry(args);
    if (program == "npm" || program == "pnpm") return package_entry(args);
    return {};
}

} // namespace excubitor::preflight
