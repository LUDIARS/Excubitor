// Domain: update
// The git state of a service's checkout (src/update/checker.ts, checkout-root.ts, git-root.ts): where its
// checkout is, how far it is from origin, its last commits and its branches. Everything is read through
// the git command; nothing here changes a checkout but `fetch`.
#pragma once

#include <lapilli/json.hpp>

#include <atomic>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::update {

using lapilli::Json;

/** repoDirOf: cwd, else the compose file's folder. */
std::optional<std::string> repo_dir_of(const Json& service);

/** findGitRoot: `dir` or one of its two parents, never the workspace root itself (EXCUBITOR_ARS_ROOT). */
std::optional<std::string> find_git_root(const std::string& dir, const std::optional<std::string>& workspace_root);

struct CheckoutRoot {
    std::optional<std::string> repo_dir;
    /** no_repo, dir_missing or not_git; unset when found. */
    std::optional<std::string> note;
};
CheckoutRoot resolve_checkout_root(const std::optional<std::string>& work_dir, const std::optional<std::string>& workspace_root);

struct UpdateStatus {
    std::string code;
    std::optional<std::string> repo_dir;
    std::optional<std::string> branch;
    long long behind = 0;
    long long ahead = 0;
    bool dirty = false;
    std::optional<std::string> note;
    bool fetched = false;

    [[nodiscard]] Json to_json() const;
};

/** What `git status` counts as an uncommitted change: not what is inside a submodule. */
std::vector<std::string> dirty_status_args();

class Checkouts {
public:
    explicit Checkouts(std::optional<std::string> workspace_root) : workspace_root_(std::move(workspace_root)) {}

    /** checkUpdate */
    [[nodiscard]] UpdateStatus check(const Json& service, bool fetch, const std::atomic<bool>* cancel = nullptr) const;
    /** checkAllUpdates: two at a time, each folder once, in catalog order. */
    [[nodiscard]] std::vector<UpdateStatus> check_all(const Json& catalog, bool fetch, const std::atomic<bool>* cancel = nullptr) const;
    /** recentCommits: {commits, note?}; a note says why there is nothing to read. */
    [[nodiscard]] Json recent_commits(const Json& service, long long limit) const;
    /** branchStatus */
    [[nodiscard]] Json branch_status(const Json& service) const;

    [[nodiscard]] const std::optional<std::string>& workspace_root() const { return workspace_root_; }

private:
    std::optional<std::string> workspace_root_;
};

/** parseBranchList */
Json parse_branch_list(const std::string& local, const std::string& remote, const std::optional<std::string>& current);

} // namespace excubitor::update
