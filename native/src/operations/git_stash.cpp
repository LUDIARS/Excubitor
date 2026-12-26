// Domain: federation
#include "operations/git_stash.hpp"

#include "common/node_path.hpp"
#include "update/checkout.hpp"

#include <lapilli/fs.hpp>
#include <lapilli/text.hpp>

#include <algorithm>
#include <filesystem>

namespace excubitor::operations {
namespace {

using update::StepResult;

/** The commit id git printed, and nothing else. */
std::optional<std::string> receipt(const process::ExecResult& result) {
    const std::string text = lapilli::text::js_trim(result.stdout_text);
    const auto is_hex = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    const bool good = result.ok && text.size() >= 40 && text.size() <= 64 && std::all_of(text.begin(), text.end(), is_hex);
    return good ? std::optional(text) : std::nullopt;
}

bool is_operation_id(const std::string& id) {
    const auto allowed = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; };
    return !id.empty() && id.size() <= 100 && std::all_of(id.begin(), id.end(), allowed);
}

std::vector<StepResult> failure(const std::string& detail) { return {{"stash", false, detail}}; }

} // namespace

std::vector<StepResult> stash_working_tree(const std::string& work_dir, const std::string& operation_id, const std::optional<std::string>& workspace_root,
                                           const process::ExecCapture& exec) {
    constexpr std::chrono::seconds kTimeout{60};
    namespace stdfs = std::filesystem;
    const auto root = update::find_git_root(work_dir, workspace_root);
    std::error_code ec;
    // A worktree or a submodule has a file there.
    if (!root || stdfs::symlink_status(lapilli::fs::from_utf8(node_path::join(*root, ".git")), ec).type() != stdfs::file_type::directory) {
        return failure("退避対象はサービス本体の git checkout に限定されています");
    }
    if (!is_operation_id(operation_id)) return failure("操作 ID が不正です");
    for (const char* name : {"MERGE_HEAD", "CHERRY_PICK_HEAD", "REVERT_HEAD", "rebase-merge", "rebase-apply"}) {
        if (stdfs::exists(lapilli::fs::from_utf8(node_path::join(node_path::join(*root, ".git"), name)), ec)) {
            return failure("merge/rebase 等の途中のため退避できません");
        }
    }
    const auto git = [&](const std::vector<std::string>& args) { return exec("git", args, *root, kTimeout, false); };
    auto status_args = update::dirty_status_args();
    status_args.push_back("-z");
    const auto branch = git({"symbolic-ref", "--quiet", "--short", "HEAD"});
    if (!branch.ok || lapilli::text::js_trim(branch.stdout_text).empty()) return failure("対象 branch を確認できません");
    const auto conflicts = git({"ls-files", "--unmerged", "-z"});
    if (!conflicts.ok || !conflicts.stdout_text.empty()) return failure("競合を解消してから退避してください");
    const auto status = git(status_args);
    if (!status.ok) return failure("未コミット変更を確認できません");
    if (status.stdout_text.empty()) return {{"stash", true, "退避する変更はありません"}};
    const auto read_stash = [&] { return git({"rev-parse", "--verify", "--quiet", "refs/stash"}); };
    const auto before = read_stash();
    if (before.ok ? !receipt(before) : before.code != 1) return failure("既存の stash を確認できません");

    const std::string message = "Excubitor operation " + operation_id;
    const auto saved = git({"stash", "push", "--include-untracked", "--message", message});
    // Looked at even after a failure: git may have saved the commit and failed to clean up after it.
    const auto hash = receipt(read_stash());
    const auto subject = hash ? git({"show", "-s", "--format=%s", *hash}) : process::ExecResult{};
    const bool created = hash && hash != receipt(before) && subject.ok && lapilli::text::js_trim(subject.stdout_text).ends_with(": " + message);
    const std::string detail = created ? "stash commit " + *hash : "新しい stash commit を確認できません";
    if (!saved.ok || !created) return failure(detail + "; 退避処理が完了していません。状態を確認し、自動で再実行しないでください");
    std::vector<StepResult> steps{{"stash", true, detail}};
    const auto remaining = git(status_args);
    const bool clean = remaining.ok && remaining.stdout_text.empty();
    steps.push_back({"stash_verify", clean,
                     !remaining.ok ? "退避後の状態を確認できません。stash commit は保持しています"
                     : !clean      ? "変更が残っています。stash commit は保持しています (submodule/入れ子のリポジトリ内は退避対象外)"
                                   : "追跡済み変更と未追跡ファイルを退避しました (ignored ファイル・submodule 内は対象外)"});
    return steps;
}

} // namespace excubitor::operations
