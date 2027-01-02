// Domain: session-run
#include "session_run/branch_door.hpp"

#include <lapilli/process.hpp>

#include <charconv>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace excubitor::session_run {

namespace {

constexpr const char* kFile = "run.json";
constexpr std::size_t kMaxDocument = 256u << 10;
constexpr std::chrono::seconds kWithin{30};
/** Up to 50 MB go up. */
constexpr std::chrono::seconds kFilesWithin{600};
/** Fetched answers are kept under this name and not among the clone's own branches. */
constexpr const char* kKept = "refs/session-run/";

std::string trimmed(std::string text) {
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
    return text;
}

class GitBranches final : public BranchWriter {
public:
    explicit GitBranches(RunBranch place) : place_(std::move(place)) {}

    bool write(const std::string& branch, const std::string& content) override {
        const auto blob = git({"hash-object", "-w", "--stdin"}, content);
        if (!blob) return false;
        auto& last = last_[branch];
        const auto commit = commit_of("100644 blob " + trimmed(*blob) + "\t" + kFile + "\n", last, "session run: ask");
        if (!commit) return false;
        // Kept even when the push is not answered: it may have arrived, and what comes next must stand on it.
        last = *commit;
        return push(*commit, branch, kWithin);
    }

    std::optional<std::string> read(const std::string& branch) override {
        const auto heads = "refs/heads/" + branch;
        const auto listed = git({"ls-remote", "--quiet", place_.remote, heads});
        if (!listed) return std::nullopt;
        const auto commit = listed->substr(0, listed->find('\t'));
        if (commit.empty()) return std::string();
        auto& seen = seen_[branch];
        if (seen.first == commit) return seen.second;
        if (!git({"fetch", "--quiet", "--no-tags", "--no-write-fetch-head", place_.remote, "+" + heads + ":" + kKept + branch})) return std::nullopt;
        const auto name = commit + ":" + kFile;
        const auto told = git({"cat-file", "-s", name});
        std::size_t size = kMaxDocument + 1;
        if (told) (void)std::from_chars(told->data(), told->data() + told->size(), size);
        if (size > kMaxDocument) return std::string();
        auto text = git({"cat-file", "blob", name});
        if (text) seen = {commit, *text};
        return text;
    }

    std::optional<std::string> write_files(const std::string& branch, const std::vector<FoundFile>& files) override {
        // The trees are made from the inside out, without an index.
        std::map<std::string, std::string> trees{{"", ""}};
        for (const auto& file : files) {
            const auto blob = git({"hash-object", "-w", "--no-filters", "--", file.path});
            if (!blob) return std::nullopt;
            const auto cut = file.name.rfind('/');
            const auto folder = cut == std::string::npos ? std::string() : file.name.substr(0, cut);
            for (auto at = folder;; at = at.substr(0, at.rfind('/'))) {
                trees.try_emplace(at);
                if (at.find('/') == std::string::npos) break;
            }
            trees[folder] += "100644 blob " + trimmed(*blob) + "\t" + file.name.substr(cut == std::string::npos ? 0 : cut + 1) + "\n";
        }
        // In reverse order of names a folder comes before the one that holds it.
        while (trees.size() > 1) {
            const auto deepest = std::prev(trees.end());
            const auto name = deepest->first;
            const auto tree = git({"mktree"}, deepest->second);
            if (!tree) return std::nullopt;
            const auto cut = name.rfind('/');
            trees[cut == std::string::npos ? std::string() : name.substr(0, cut)] += "040000 tree " + trimmed(*tree) + "\t" + name.substr(cut == std::string::npos ? 0 : cut + 1) + "\n";
            trees.erase(name);
        }
        const auto commit = commit_of(trees.begin()->second, "", "session run: files");
        if (!commit || !push(*commit, branch, kFilesWithin)) return std::nullopt;
        return commit;
    }

    std::optional<std::string> answer(const std::string& branch, const std::string& commit) {
        const auto kept = kKept + branch;
        if (!git({"fetch", "--quiet", "--no-tags", "--no-write-fetch-head", place_.remote, "+refs/heads/" + branch + ":" + kept}, {}, kFilesWithin)) return std::nullopt;
        if (!git({"merge-base", "--is-ancestor", commit, kept})) return std::nullopt;
        return git({"cat-file", "blob", commit + ":answer.md"});
    }

private:
    std::optional<std::string> commit_of(const std::string& entries, const std::string& parent, const char* message) {
        const auto tree = git({"mktree"}, entries);
        if (!tree) return std::nullopt;
        std::vector<std::string> args{"commit-tree", trimmed(*tree), "-m", message};
        if (!parent.empty()) args.insert(args.end(), {"-p", parent});
        const auto commit = git(std::move(args));
        return commit ? std::optional(trimmed(*commit)) : std::nullopt;
    }
    /** Never forced: a branch that another runner of the same attempt has begun refuses this one. */
    bool push(const std::string& commit, const std::string& branch, std::chrono::milliseconds within) { return git({"push", "--quiet", place_.remote, commit + ":refs/heads/" + branch}, {}, within).has_value(); }

    std::optional<std::string> git(std::vector<std::string> args, const std::string& input = {}, std::chrono::milliseconds within = kWithin) const {
        lapilli::process::Spec spec;
        // No upkeep in the background: it would be counted among what the product left behind.
        spec.argv = {"git", "-C", place_.repository, "-c", "gc.auto=0", "-c", "maintenance.auto=false"};
        spec.argv.insert(spec.argv.end(), std::make_move_iterator(args.begin()), std::make_move_iterator(args.end()));
        spec.env = {{"GIT_TERMINAL_PROMPT", "0"}, {"LC_ALL", "C"}, {"GIT_AUTHOR_NAME", "session-runner"}, {"GIT_AUTHOR_EMAIL", "session-runner@localhost"}, {"GIT_COMMITTER_NAME", "session-runner"}, {"GIT_COMMITTER_EMAIL", "session-runner@localhost"}};
        spec.stdin_data = input;
        spec.timeout = within;
        spec.max_stdout = 4u << 20;
        spec.stderr_tail_only = true;
        spec.max_stderr = 4096;
        auto result = lapilli::process::run(spec);
        if (result.spawn_error || result.exit_code != 0 || result.timed_out || result.output_overflow) return std::nullopt;
        return std::move(result.out);
    }

    RunBranch place_;
    std::map<std::string, std::string> last_;
    std::map<std::string, std::pair<std::string, std::string>> seen_;
};

} // namespace

std::unique_ptr<BranchWriter> git_branches(const RunBranch& place) { return std::make_unique<GitBranches>(place); }

std::optional<std::string> read_answer(const RunBranch& place, const std::string& branch, const std::string& commit) { return GitBranches(place).answer(branch, commit); }

} // namespace excubitor::session_run
