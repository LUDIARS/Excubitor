// Domain: service-startup
// The commit a checkout is on, read from `.git` without a child process (src/scanner/git-fs.ts):
// a normal .git directory or a `gitdir:` file (worktree / submodule) with its commondir, loose
// refs and packed-refs, and a detached HEAD. When `.git` cannot be read that way, the Node version
// asks `git rev-parse --short=12 HEAD` (src/scanner/git.ts readHead); so does this.
#pragma once

#include <optional>
#include <string>

namespace excubitor::process {

struct GitCheckout {
    std::string worktree_root;
    std::string git_dir;
    std::string common_dir;
};

/** locateGitCheckout(cwd): the nearest checkout at or above cwd (64 levels at most). */
std::optional<GitCheckout> locate_git_checkout(const std::string& cwd);

struct GitHead {
    /** The branch ("HEAD" when detached). */
    std::optional<std::string> branch;
    /** 12 characters; nullopt on an unborn branch. */
    std::optional<std::string> hash;
};
/** readHead(checkout, cwd): from `.git`, else from the git command. */
GitHead read_head(const std::optional<GitCheckout>& checkout, const std::string& cwd);

/** The 12-character hash of HEAD, or nullopt (unborn branch, unreadable, not a checkout). */
std::optional<std::string> read_head_hash(const std::string& cwd);

} // namespace excubitor::process
