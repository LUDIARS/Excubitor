// Domain: update
// @spec Excubitor service update
#include "update/steps.hpp"

#include "common/json_fields.hpp"
#include "common/node_path.hpp"
#include "process/git_head.hpp"
#include "update/progress.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <filesystem>

namespace excubitor::update {
namespace {

constexpr std::chrono::seconds kGitTimeout{60};
/** A submodule's first clone fetches a whole repository. */
constexpr std::chrono::seconds kSubmoduleTimeout{300};
constexpr std::chrono::seconds kInstallTimeout{300};
constexpr std::chrono::seconds kBuildTimeout{1800};

bool exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(lapilli::fs::from_utf8(path), ec);
}

/** a || b || c */
std::string first_text(std::initializer_list<std::string> values) {
    for (const auto& value : values) {
        if (!value.empty()) return value;
    }
    return {};
}

} // namespace

Json steps_json(const std::vector<StepResult>& steps) {
    Json out = Json::array();
    for (const auto& step : steps) out.push_back(step.to_json());
    return out;
}

Progress& Progress::none() {
    static Progress nothing;
    return nothing;
}

std::string output_tail(const std::string& text) {
    const std::string trimmed = lapilli::text::js_trim(text);
    return lapilli::text::js_length(trimmed) > 800 ? "…" + lapilli::text::js_slice(trimmed, -800) : trimmed;
}

UpdateSteps::UpdateSteps(const Checkouts& checkouts, process::ExecCapture exec) : checkouts_(checkouts), exec_(std::move(exec)) {
    if (!exec_) {
        exec_ = [](const std::string& command, const std::vector<std::string>& args, const std::string& cwd, std::chrono::milliseconds timeout,
                   bool shell) { return process::exec_capture(command, args, cwd, timeout, shell); };
    }
}

RepoCheck UpdateSteps::check_ready(const Json& service) const {
    const auto work_dir = repo_dir_of(service);
    const auto repo_dir = work_dir ? find_git_root(*work_dir, checkouts_.workspace_root()) : std::nullopt;
    if (!repo_dir) return {std::nullopt, {"repo", false, "no git repository"}};
    const auto status = checkouts_.check(service, false);
    if (status.dirty) return {std::nullopt, {"dirty_check", false, "未コミット変更があるため中断 (手動で commit/stash してください)"}};
    if (!status.branch) return {std::nullopt, {"branch", false, "ブランチを特定できません"}};
    return {RepoReady{*repo_dir, *work_dir, *status.branch}, {}};
}

std::vector<StepResult> UpdateSteps::fast_forward(const std::string& repo_dir, const std::string& branch, Progress& progress) const {
    const auto git = [&](const std::vector<std::string>& args) { return exec_("git", args, repo_dir, kGitTimeout, false); };
    std::vector<StepResult> steps;
    progress.enter("fetch");
    auto main = git({"fetch", "--quiet", "origin", "main"});
    if (main.ok && branch == "main") progress.enter("merge");
    if (main.ok) main = branch == "main" ? git({"merge", "--ff-only", "origin/main"}) : git({"fetch", "--quiet", "origin", "main:refs/heads/main"});
    steps.push_back({"main", main.ok, output_tail(first_text({main.stderr_text, main.stdout_text, main.ok ? "" : "main update failed"}))});
    if (!main.ok) return steps;
    const auto fetch = git({"fetch", "--quiet", "origin", branch});
    steps.push_back({"fetch", fetch.ok, output_tail(first_text({fetch.stderr_text, fetch.stdout_text}))});
    if (!fetch.ok) return steps;
    progress.enter("merge");
    const auto pull = git({"merge", "--ff-only", "origin/" + branch});
    steps.push_back({"pull", pull.ok, output_tail(pull.ok ? pull.stdout_text + pull.stderr_text
                                                          : first_text({pull.stderr_text, "ff-only マージ不可 (分岐あり)"}))});
    if (!pull.ok) return steps;
    progress.result("gitHash", fields::or_null(process::read_head_hash(repo_dir)));
    progress.enter("submodules");
    if (auto submodules = sync_submodules(repo_dir)) steps.push_back(std::move(*submodules));
    return steps;
}

std::optional<StepResult> UpdateSteps::sync_submodules(const std::string& repo_dir) const {
    if (!exists(node_path::join(repo_dir, ".gitmodules"))) return std::nullopt;
    // sync first: a changed URL has to be known before the update.
    const auto sync = exec_("git", {"submodule", "sync", "--recursive"}, repo_dir, kGitTimeout, false);
    if (!sync.ok) return StepResult{"submodules", false, output_tail(first_text({sync.stderr_text, sync.stdout_text, "submodule sync failed"}))};
    const auto update = exec_("git", {"submodule", "update", "--init", "--recursive"}, repo_dir, kSubmoduleTimeout, false);
    return StepResult{"submodules", update.ok,
                      output_tail(update.ok ? first_text({lapilli::text::js_trim(update.stdout_text + update.stderr_text), "up to date"})
                                            : first_text({update.stderr_text, "submodule update failed"}))};
}

std::optional<StepResult> UpdateSteps::install(const std::string& dir, bool prefer_offline, const std::string& prefix) const {
    const std::string where = prefix.empty() ? dir : node_path::join(dir, prefix);
    if (!exists(node_path::join(where, "package.json"))) return std::nullopt;
    // A build needs its compiler even where NODE_ENV is production; --no-save: a lock file written back
    // would stop the next update at the dirty check.
    std::vector<std::string> args{"install", "--include=dev", "--no-save"};
    if (prefer_offline) args.insert(args.end(), {"--prefer-offline", "--no-audit", "--no-fund"});
    const auto npm = exec_("npm", args, where, kInstallTimeout, true);
    return StepResult{prefix.empty() ? "install" : "install:" + prefix, npm.ok, output_tail(npm.ok ? npm.stdout_text : npm.stderr_text)};
}

std::optional<StepResult> UpdateSteps::build(const Json& service, const std::string& repo_dir, bool automatic) const {
    const std::string dir = fields::text(service, "cwd").value_or(repo_dir);
    const std::string command = fields::text_or_empty(service, "build_command");
    if (!command.empty()) {
        const auto build = exec_(command, {}, dir, kBuildTimeout, true);
        return StepResult{"build", build.ok, output_tail(build.ok ? build.stdout_text : build.stderr_text)};
    }
    if (automatic && has_build_script(dir)) return npm_build(dir);
    return std::nullopt;
}

bool build_is_the_one_of_start(const Json& service) {
    return !fields::text_or_empty(service, "build_command").empty() && !fields::text_or_empty(service, "cwd").empty();
}

StepResult UpdateSteps::npm_build(const std::string& dir, const std::string& prefix) const {
    const auto build = exec_("npm", {"run", "build"}, prefix.empty() ? dir : node_path::join(dir, prefix), kBuildTimeout, true);
    return {prefix.empty() ? "build" : "build:" + prefix, build.ok, output_tail(build.ok ? build.stdout_text : build.stderr_text)};
}

bool has_build_script(const std::string& dir) {
    const auto file = lapilli::fs::read_file(lapilli::fs::from_utf8(node_path::join(dir, "package.json")), 16u << 20);
    const auto package = file.status == lapilli::fs::ReadStatus::ok ? lapilli::json::try_parse(file.bytes) : std::nullopt;
    // A broken package.json is not built; its install shows the failure.
    const Json* scripts = package ? fields::member(*package, "scripts") : nullptr;
    return scripts != nullptr && fields::text(*scripts, "build").has_value();
}

} // namespace excubitor::update
