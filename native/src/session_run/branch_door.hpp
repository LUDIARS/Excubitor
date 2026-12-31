// Domain: session-run
// The way to the ledger for a runner in a cloud session (contract cc-run-branch/1; Concordia, spec/feature/run-branch.md).
// Nothing of ours is open to the internet, so the runner writes what it would have posted to a branch on GitHub, and the head
// office's Nexus carries it to the ledger and writes the answer to the branch next to it. No key and no credential comes here.
#pragma once

#include "session_run/plan.hpp"
#include "session_run/runner.hpp"

#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace excubitor::session_run {

struct FoundFile {
    /** Relative, with '/'. */
    std::string name;
    /** Absolute. */
    std::string path;
};

/** Only commits, trees and pushes of this attempt's own branches. False or empty when it could not; throws nothing. */
class BranchWriter {
public:
    virtual ~BranchWriter() = default;
    /** Puts `run.json` on top of what this writer pushed before. A branch that somebody else has begun is not touched. */
    virtual bool write(const std::string& branch, const std::string& content) = 0;
    /** The `run.json` of a branch: nullopt when it could not be asked, empty when there is none. */
    virtual std::optional<std::string> read(const std::string& branch) = 0;
    /** The files as one commit of a new branch. Its commit. */
    virtual std::optional<std::string> write_files(const std::string& branch, const std::vector<FoundFile>& files) = 0;
};

/** With git, inside the clone that the cloud session was given. Its working tree and its own branches are not touched. */
std::unique_ptr<BranchWriter> git_branches(const RunBranch& place);

/**
 * The answer.md of an earlier attempt, out of the branch of files it left. The commit must be of that branch.
 * Nullopt when it cannot be had; throws nothing.
 */
std::optional<std::string> read_answer(const RunBranch& place, const std::string& branch, const std::string& commit);

struct BranchDoorSettings {
    std::chrono::milliseconds look_every{std::chrono::seconds(5)};
    std::chrono::milliseconds claim_answer{std::chrono::seconds(30)};
    std::chrono::milliseconds finish_answer{std::chrono::seconds(60)};
};

/** What the runner takes for post(); one attempt, one door. */
class BranchDoor {
public:
    using Clock = std::function<std::chrono::milliseconds()>;
    using Sleep = std::function<void(std::chrono::milliseconds)>;
    /** `files_dir`: where the product put what it made; empty for a product that makes no files. */
    BranchDoor(BranchWriter& branches, const std::string& attempt_id, std::string files_dir, Clock clock, Sleep sleep, BranchDoorSettings settings = {});

    CcAnswer post(const std::string& path, const std::string& bearer, const std::string& body);

private:
    struct Ask {
        long long seq = 0;
        std::string body;
        long long told = 0;
    };
    std::optional<CcAnswer> answer_to(const std::string& call);
    bool push();
    void put_files();

    BranchWriter& branches_;
    std::string attempt_id_;
    std::string branch_;
    std::string files_dir_;
    Clock clock_;
    Sleep sleep_;
    BranchDoorSettings settings_;
    std::map<std::string, Ask> asks_;
    std::optional<lapilli::Json> files_;
    std::string files_problem_;
    std::string pushed_;
};

/** The files under a folder, or why they are not taken: `too_many`, `too_large`, `unusable_name`, `unreadable`. */
struct FoundFiles {
    std::vector<FoundFile> files;
    std::string problem;
};
FoundFiles files_under(const std::string& folder);

} // namespace excubitor::session_run
