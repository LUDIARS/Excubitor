// Domain: federation
#include "operations/mesh_source.hpp"

#include "common/file_digest.hpp"
#include "common/json_fields.hpp"
#include "common/temp_folder.hpp"
#include "federation/mesh_policy.hpp"
#include "process/git_head.hpp"

#include <lapilli/text.hpp>

#include <algorithm>

namespace excubitor::operations {
namespace {

using federation::RemotePeer;
using update::output_tail;
using update::StepResult;

constexpr std::chrono::minutes kGitTimeout{5};

bool is_hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

/** The first word of `git bundle list-heads`: the commit main is at. */
std::string head_of(const process::ExecResult& listed) {
    if (!listed.ok) return "unknown";
    const std::string text = lapilli::text::js_trim(listed.stdout_text);
    const std::string head = text.substr(0, text.find_first_of(" \t\r\n"));
    return head.empty() ? "unknown" : head;
}

std::string digest_or_unknown(const std::string& file) {
    try {
        return file_sha256(file);
    } catch (const std::exception&) {
        return "unknown";
    }
}

} // namespace

void require_approved_bundle(const env::Reader& env, const std::string& repository, const std::string& file) {
    const auto config = federation::read_mesh_config(env);
    const auto expected = config.artifacts.find(repository);
    if (expected == config.artifacts.end()) throw std::runtime_error("mesh_artifact_not_approved");
    if (file_sha256(file) != expected->second) throw std::runtime_error("mesh_artifact_digest_mismatch");
}

std::vector<StepResult> fast_forward_from_mesh(const RemotePeer& peer, const std::string& repository, const std::string& repo_dir, const std::string& branch,
                                               const MeshSourceDeps& deps, update::Progress& progress) {
    progress.enter("fetch");
    if (branch != "main") return {{"mesh_branch", false, "依頼元から受け取れるのは main だけです (この checkout は " + branch + ")"}};
    const auto git = [&](const std::vector<std::string>& args) { return deps.exec("git", args, repo_dir, kGitTimeout, false); };
    const TempFolder folder("excubitor-mesh-");
    const std::string file = folder.file("main.bundle");
    std::vector<StepResult> steps;
    const auto got = deps.download(peer, repository, file);
    if (got.ok && got.up_to_date) return {{"mesh_approval", false, "approved full bundle required"}};
    steps.push_back({"mesh_fetch", got.ok, got.ok ? "bundle from " + peer.name : got.error.value_or("download failed")});
    if (!got.ok) return steps;
    try {
        deps.approve(repository, file);
    } catch (const std::exception&) {
        // What the administrator compares before approving it; reading the header imports nothing.
        const std::string head = head_of(git({"bundle", "list-heads", file, "refs/heads/main"}));
        steps.push_back({"mesh_approval", false,
                         "bundle is not approved by the local administrator (sha256=" + digest_or_unknown(file) + ", main=" + head + ")"});
        return steps;
    }
    const auto verify = git({"bundle", "verify", file});
    steps.push_back({"mesh_verify", verify.ok, output_tail(verify.ok ? verify.stdout_text : verify.stderr_text)});
    if (!verify.ok) return steps;
    const auto fetch = git({"fetch", "--quiet", file, std::string("+refs/heads/main:") + kMeshRemoteRef});
    steps.push_back({"mesh_import", fetch.ok, output_tail(fetch.stderr_text.empty() ? fetch.stdout_text : fetch.stderr_text)});
    if (!fetch.ok) return steps;
    progress.enter("merge");
    const auto merge = git({"merge", "--ff-only", kMeshRemoteRef});
    steps.push_back({"pull", merge.ok,
                     output_tail(merge.ok ? merge.stdout_text : merge.stderr_text.empty() ? "ff-only マージ不可 (分岐あり)" : merge.stderr_text)});
    if (!merge.ok) return steps;
    progress.result("gitHash", fields::or_null(process::read_head_hash(repo_dir)));
    progress.enter("submodules");
    // The bundle carries this repository only: a submodule that moved has to be fetched, which shows here when it cannot.
    if (auto submodules = deps.steps->sync_submodules(repo_dir)) steps.push_back(std::move(*submodules));
    return steps;
}

void clone_from_mesh(const RemotePeer& peer, const std::string& repository, const std::string& target, const std::string& root, const MeshSourceDeps& deps) {
    const TempFolder folder("excubitor-mesh-clone-");
    const std::string file = folder.file("main.bundle");
    const auto got = deps.download(peer, repository, file);
    if (!got.ok || got.up_to_date) throw std::runtime_error("bundle from " + peer.name + " failed: " + got.error.value_or("no bundle"));
    deps.approve(repository, file);
    const auto listed = deps.exec("git", {"bundle", "list-heads", file}, root, kGitTimeout, false);
    std::string lines = listed.stdout_text;
    std::erase(lines, '\r');
    lines += '\n';
    if (!listed.ok || lines.find(" refs/heads/main\n") == std::string::npos) throw std::runtime_error("bundle from " + peer.name + " has no main");
    const auto cloned = deps.exec("git", {"clone", "--branch", "main", "--single-branch", "--", file, target}, root, kGitTimeout, false);
    if (!cloned.ok) throw std::runtime_error("clone from bundle failed; inspect checkout on the destination");
    const auto origin = deps.exec("git", {"remote", "set-url", "origin", "https://github.com/" + repository + ".git"}, target, kGitTimeout, false);
    if (!origin.ok) throw std::runtime_error("setting origin after bundle clone failed");
}

bool is_repository_name(const std::string& text) {
    const auto slash = text.find('/');
    const auto part = [](std::string_view name) {
        const auto allowed = [](char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-'; };
        return !name.empty() && std::all_of(name.begin(), name.end(), allowed);
    };
    return slash != std::string::npos && part(std::string_view(text).substr(0, slash)) && part(std::string_view(text).substr(slash + 1));
}

bool is_commit_hash(const std::string& text) { return text.size() >= 7 && text.size() <= 64 && std::all_of(text.begin(), text.end(), is_hex); }

std::optional<std::string> find_repository_checkout(const Json& catalog, const std::string& repository) {
    const std::string wanted = lapilli::text::ascii_lower(repository);
    for (const Json& service : fields::list(catalog, "services")) {
        if (lapilli::text::ascii_lower(fields::text_or_empty(service, "repo")) != wanted) continue;
        const auto dir = update::repo_dir_of(service);
        const auto checkout = dir ? process::locate_git_checkout(*dir) : std::nullopt;
        if (checkout) return checkout->worktree_root;
    }
    return std::nullopt;
}

std::optional<std::string> main_commit(const std::string& repo_dir, const process::ExecCapture& exec) {
    const auto main = exec("git", {"rev-parse", "--verify", "refs/heads/main"}, repo_dir, kGitTimeout, false);
    return main.ok ? std::optional(lapilli::text::js_trim(main.stdout_text)) : std::nullopt;
}

Bundle create_main_bundle(const std::string& repo_dir, const std::optional<std::string>& have, const process::ExecCapture& exec) {
    constexpr int kShownError = -300;
    const auto git = [&](const std::vector<std::string>& args) { return exec("git", args, repo_dir, kGitTimeout, false); };
    const auto main = main_commit(repo_dir, exec);
    Bundle bundle;
    if (!main) {
        bundle.status = 404;
        bundle.error = "this node has no local main branch for the repository";
        return bundle;
    }
    if (have && main->starts_with(*have)) return bundle;
    auto folder = std::make_shared<TempFolder>("excubitor-bundle-");
    const std::string file = folder->file("main.bundle");
    std::vector<std::string> args{"bundle", "create", file, "refs/heads/main"};
    // A commit this side does not know leaves nothing to compare with: everything goes.
    if (have && git({"cat-file", "-e", *have + "^{commit}"}).ok) args.push_back("^" + *have);
    const auto created = git(args);
    if (created.ok) {
        bundle.folder = std::move(folder);
        bundle.path = file;
        return bundle;
    }
    // The other side is ahead of this main.
    if (lapilli::text::ascii_lower(created.stderr_text).find("empty bundle") != std::string::npos) return bundle;
    bundle.status = 500;
    bundle.error = "git bundle create failed: " + lapilli::text::js_slice(lapilli::text::js_trim(created.stderr_text), kShownError);
    return bundle;
}

} // namespace excubitor::operations
