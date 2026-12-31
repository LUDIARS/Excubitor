// Domain: startup-preflight
#include "preflight/cli.hpp"

#include "common/node_path.hpp"

#include <lapilli/fs.hpp>

#include <filesystem>
#include <optional>
#include <string_view>

namespace excubitor::preflight {
namespace {

struct Arguments {
    Request request;
    std::string root;
    bool json = false;
};

/** nullopt with `error` when the arguments are not understood. */
std::optional<Arguments> parse(const std::vector<std::string>& args, std::string& error) {
    constexpr std::string_view kRoot = "--root=";
    Arguments out;
    for (const std::string& argument : args) {
        if (argument == "--json") {
            out.json = true;
        } else if (argument == "--external") {
            out.request.external = true;
        } else if (argument.starts_with(kRoot) && argument.size() > kRoot.size()) {
            out.root = argument.substr(kRoot.size());
        } else if (argument.starts_with('-') || !is_valid_code(argument)) {
            error = "分からない引数: " + argument;
            return std::nullopt;
        } else {
            out.request.codes.push_back(argument);
        }
    }
    if (out.request.codes.size() > kMaxCodes) {
        error = "一度に調べられるのは " + std::to_string(kMaxCodes) + " 件まで";
        return std::nullopt;
    }
    return out;
}

} // namespace

local_control::CtlResult run_cli(const std::vector<std::string>& args, const std::string& cwd,
                                 const std::function<Report(const Request&, const std::string& root_dir)>& run) {
    std::string error;
    const auto parsed = parse(args, error);
    if (!parsed) {
        return {2, "", "excubitorctl: " + error + "\nUsage:\n  excubitorctl preflight [<code>...] [--external] [--root=<dir>] [--json]\n"};
    }
    const Report report = run(parsed->request, node_path::resolve(cwd, parsed->root));
    return {exit_code(result_of(report)), parsed->json ? lapilli::json::stringify(to_json(report)) + "\n" : render(report), ""};
}

local_control::CtlResult run_cli(const std::vector<std::string>& args) {
    return run_cli(args, lapilli::fs::to_utf8(std::filesystem::current_path()),
                   [](const Request& request, const std::string& root_dir) { return preflight::run(request, process_context(root_dir, "caller")); });
}

} // namespace excubitor::preflight
