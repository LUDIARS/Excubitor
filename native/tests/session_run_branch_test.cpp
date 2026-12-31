// Domain: session-run
// The way over the branches of a repository: what is written, what is waited for, and which files go along. The first part with a
// fake repository, the last test with git and a repository in a folder of this machine (not GitHub).
#include "session_run/branch_door.hpp"
#include "support/test_support.hpp"

#include <lapilli/crypto.hpp>
#include <lapilli/fs.hpp>
#include <lapilli/process.hpp>
#include <lapilli/test/check.hpp>

#include <filesystem>
#include <fstream>
#include <map>

using namespace excubitor::session_run;
using excubitor::test::TempDir;
using lapilli::Json;
using std::chrono::milliseconds;

namespace {

const std::string kAttempt = "e1-aa.bb";
const std::string kBranch = "claude/run-" + lapilli::crypto::sha256_hex(kAttempt);
constexpr const char* kClaim = "/v1/session-runs/attempts/claim";
constexpr const char* kReport = "/v1/session-runs/attempts/report";
constexpr const char* kFinish = "/v1/session-runs/attempts/finish";

struct FakeBranches final : BranchWriter {
    std::vector<Json> written;
    std::string answers;
    std::vector<FoundFile> files;
    bool down = false;
    bool files_fail = false;
    bool write(const std::string& branch, const std::string& content) override {
        LAPILLI_CHECK_EQ(branch, kBranch);
        if (down) return false;
        written.push_back(Json::parse(content));
        return true;
    }
    std::optional<std::string> read(const std::string& branch) override {
        LAPILLI_CHECK_EQ(branch, kBranch + "-cc");
        return down ? std::nullopt : std::optional(answers);
    }
    std::optional<std::string> write_files(const std::string& branch, const std::vector<FoundFile>& found) override {
        LAPILLI_CHECK_EQ(branch, kBranch + "-files");
        files = found;
        return files_fail ? std::nullopt : std::optional(std::string(40, 'a'));
    }
};

struct World {
    FakeBranches branches;
    milliseconds now{0};
    int slept = 0;
    std::function<void()> while_waiting = [] {};
    BranchDoor door;
    explicit World(const std::string& files_dir = "")
        : door(branches, kAttempt, files_dir, [this] { return now; }, [this](milliseconds time) { now += time, ++slept, while_waiting(); }) {}
    void answer(const std::string& call, long long seq, int status, const Json& body, const std::string& attempt = kAttempt) {
        auto all = branches.answers.empty() ? Json{{"contract", "cc-run-branch/1"}, {"attemptId", attempt}} : Json::parse(branches.answers);
        all[call] = Json{{"seq", seq}, {"status", status}, {"body", body}};
        branches.answers = all.dump();
    }
};

Json body_of(const Json& more = Json::object()) {
    Json out{{"attemptId", kAttempt}};
    out.update(more);
    return out;
}

void put(const std::filesystem::path& path, const std::string& text) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string run_git(const std::vector<std::string>& args) {
    lapilli::process::Spec spec;
    spec.argv = {"git"};
    spec.argv.insert(spec.argv.end(), args.begin(), args.end());
    const auto result = lapilli::process::run(spec);
    if (result.exit_code != 0) throw lapilli::test::Failure("git " + args.front() + ": " + result.err);
    return result.out;
}

} // namespace

LAPILLI_TEST("a claim goes to the branch without its random bits, and the answer comes back without the key") {
    World world;
    const auto ask = body_of(Json{{"nonce", "secret-bits"}}).dump();
    LAPILLI_CHECK_EQ(world.door.post(kClaim, "", ask).status, 0);  // no answer in time
    LAPILLI_CHECK(world.now >= std::chrono::seconds(30));
    LAPILLI_CHECK_EQ(world.branches.written.size(), std::size_t{1});
    LAPILLI_CHECK_EQ(world.branches.written[0], (Json{{"contract", "cc-run-branch/1"}, {"attemptId", kAttempt}, {"claim", Json{{"seq", 1}, {"body", body_of()}}}}));
    world.while_waiting = [&] { world.answer("claim", 1, 200, Json{{"granted", true}, {"work", Json{{"kind", "one-shot"}}}}); };
    const auto granted = world.door.post(kClaim, "", ask);
    LAPILLI_CHECK_EQ(world.branches.written.size(), std::size_t{1});  // the same ask is not written again
    LAPILLI_CHECK_EQ(granted.status, 200);
    LAPILLI_CHECK(!Json::parse(granted.body).at("key").get<std::string>().empty());
    World denied;
    denied.answer("claim", 1, 200, Json{{"granted", false}, {"reason", "key_expired"}});
    LAPILLI_CHECK(!Json::parse(denied.door.post(kClaim, "", ask).body).contains("key"));
    // Somebody else's answer is none
    World other;
    other.answer("claim", 1, 200, Json{{"granted", true}}, "another");
    LAPILLI_CHECK_EQ(other.door.post(kClaim, "", ask).status, 0);
}

LAPILLI_TEST("a report does not wait; the answer to an earlier one still tells of a cancel, once") {
    World world;
    LAPILLI_CHECK_EQ(world.door.post(kReport, "k", body_of(Json{{"sequence", 1}}).dump()).status, 0);
    LAPILLI_CHECK_EQ(world.slept, 0);
    world.answer("report", 1, 200, Json{{"accepted", true}, {"cancel", true}});
    const auto told = world.door.post(kReport, "k", body_of(Json{{"sequence", 2}}).dump());
    LAPILLI_CHECK(told.status == 200 && Json::parse(told.body).at("cancel").get<bool>());
    LAPILLI_CHECK_EQ(world.door.post(kReport, "k", body_of(Json{{"sequence", 3}}).dump()).status, 0);
    LAPILLI_CHECK_EQ(world.branches.written.back().at("report").at("seq").get<int>(), 3);
    world.branches.down = true;
    LAPILLI_CHECK_EQ(world.door.post(kReport, "k", body_of(Json{{"sequence", 4}}).dump()).status, 0);
}

LAPILLI_TEST("a result counts as kept once it is on the branch; before that it is sent again") {
    World world;
    const auto result = body_of(Json{{"outcome", "succeeded"}}).dump();
    world.branches.down = true;
    LAPILLI_CHECK_EQ(world.door.post(kFinish, "k", result).status, 0);
    world.branches.down = false;
    const auto kept = world.door.post(kFinish, "k", result);
    LAPILLI_CHECK_EQ(kept.status, 202);
    LAPILLI_CHECK_EQ(Json::parse(kept.body).at("status").get<std::string>(), std::string("kept"));
    LAPILLI_CHECK_EQ(world.branches.written.size(), std::size_t{1});
    LAPILLI_CHECK(!world.branches.written[0].at("finish").contains("files"));
    World quick;
    quick.answer("finish", 1, 200, Json{{"status", "accepted"}});
    LAPILLI_CHECK_EQ(quick.door.post(kFinish, "k", result).status, 200);
    LAPILLI_CHECK_EQ(quick.slept, 0);
}

LAPILLI_TEST("what the product made goes to a branch of its own; what cannot go is named, and the result still goes") {
    TempDir dir;
    const auto folder = dir.file("files");
    put(folder + "/b/2.png", "two");
    put(folder + "/1.png", "one");
    const auto result = body_of().dump();
    World world(folder);
    world.answer("finish", 1, 200, Json{{"status", "accepted"}});
    (void)world.door.post(kFinish, "k", result);
    LAPILLI_CHECK_EQ(world.branches.files.size(), std::size_t{2});
    LAPILLI_CHECK_EQ(world.branches.files[0].name + " " + world.branches.files[1].name, std::string("1.png b/2.png"));
    LAPILLI_CHECK_EQ(world.branches.written.at(0).at("finish").at("files"), (Json{{"ref", kBranch + "-files"}, {"commit", std::string(40, 'a')}, {"count", 2}}));
    const auto problem = [&](const std::string& at, bool fail = false) {
        World each(at);
        each.branches.files_fail = fail;
        (void)each.door.post(kFinish, "k", result);
        return each.branches.written.at(0).at("finish").at("filesProblem").get<std::string>();
    };
    LAPILLI_CHECK_EQ(problem(folder, true), std::string("not_pushed"));
    LAPILLI_CHECK_EQ(problem(dir.file("nothing")), std::string("none"));
    put(dir.file("bad") + "/a b.png", "x");
    LAPILLI_CHECK_EQ(problem(dir.file("bad")), std::string("unusable_name"));
    for (int i = 0; i < 101; ++i) put(dir.file("many") + "/" + std::to_string(i), "x");
    LAPILLI_CHECK_EQ(problem(dir.file("many")), std::string("too_many"));
#ifndef _WIN32
    std::filesystem::create_directories(dir.file("link"));
    std::filesystem::create_symlink("/etc/hostname", dir.file("link") + "/a");
    LAPILLI_CHECK_EQ(problem(dir.file("link")), std::string("unusable_name"));
#endif
}

LAPILLI_TEST("the runner's list: one way to the ledger, and a folder for files only together with its place in the arguments") {
    const std::string root = lapilli::fs::to_posix(std::filesystem::absolute(std::filesystem::temp_directory_path()));
    const auto config = [&](const Json& way, const Json& more = Json::object()) {
        Json product{{"service", "s"}, {"operation", "o"}, {"profile", "p"}, {"executable", root + "/shot"}, {"args", {"--out", "{filesDir}/{input.name}"}}, {"cwd", root}, {"filesDir", root + "/runs"}};
        product.update(more);
        Json out{{"products", Json::array({product})}};
        out.update(way);
        return out.dump();
    };
    const auto refused = [&](const std::string& text) {
        try {
            (void)parse_config(text);
        } catch (const PlanError&) {
            return true;
        }
        return false;
    };
    const auto good = parse_config(config(Json{{"runBranch", Json{{"repository", root}}}}));
    LAPILLI_CHECK(good.run_branch && good.run_branch->remote == "origin");
    // A value that names the folder's place stays as it is
    LAPILLI_CHECK_EQ(make_arguments(good.products[0], Json{{"name", "{filesDir}"}}, "/here").at(1), std::string("/here/{filesDir}"));
    for (const auto& way : {Json{{"runBranch", Json{{"repository", "repo"}}}}, Json{{"runBranch", Json{{"repository", root}, {"remote", "ext::sh"}}}}, Json{{"runBranch", Json{{"repository", root}, {"remote", "-x"}}}},
                            Json{{"runBranch", Json{{"repository", root}}}, {"ccUrl", "http://127.0.0.1:1"}}, Json::object()}) {
        LAPILLI_CHECK(refused(config(way)));
    }
    const Json way{{"runBranch", Json{{"repository", root}}}};
    LAPILLI_CHECK(refused(config(way, Json{{"args", Json::array()}})));
    LAPILLI_CHECK(refused(config(way, Json{{"filesDir", "runs"}})));
}

LAPILLI_TEST("with git: the clone's own work is left alone, files keep their folders, and a second runner of the attempt cannot write") {
    TempDir dir;
    run_git({"init", "--quiet", "--bare", dir.file("remote.git")});
    const auto clone = [&](const char* name) {
        run_git({"init", "--quiet", dir.file(name)});
        run_git({"-C", dir.file(name), "remote", "add", "origin", dir.file("remote.git")});
        return git_branches({dir.file(name), "origin"});
    };
    const auto first = clone("one");
    put(dir.file("one") + "/work.txt", "unsaved");
    LAPILLI_CHECK_EQ(first->read(kBranch).value_or("?"), std::string());
    LAPILLI_CHECK(first->write(kBranch, "1"));
    LAPILLI_CHECK(first->write(kBranch, "2"));
    LAPILLI_CHECK_EQ(first->read(kBranch).value_or("?"), std::string("2"));
    const auto second = clone("two");
    LAPILLI_CHECK(!second->write(kBranch, "3"));
    LAPILLI_CHECK_EQ(second->read(kBranch).value_or("?"), std::string("2"));
    put(dir.file("made") + "/a/b/1.bin", std::string("\0\r\n", 3));
    put(dir.file("made") + "/a-b/2.txt", "two");
    put(dir.file("made") + "/3.txt", "three");
    const auto found = files_under(dir.file("made"));
    const auto commit = first->write_files(kBranch + "-files", found.files);
    LAPILLI_CHECK(commit.has_value());
    const auto remote = dir.file("remote.git");
    LAPILLI_CHECK_EQ(run_git({"-C", remote, "ls-tree", "-r", "--name-only", *commit}), std::string("3.txt\na-b/2.txt\na/b/1.bin\n"));
    LAPILLI_CHECK_EQ(run_git({"-C", remote, "cat-file", "blob", *commit + ":a/b/1.bin"}), std::string("\0\r\n", 3));
    LAPILLI_CHECK_EQ(run_git({"-C", remote, "log", "-1", "--format=%an <%ae>", kBranch}), std::string("session-runner <session-runner@localhost>\n"));
    LAPILLI_CHECK_EQ(run_git({"-C", dir.file("one"), "status", "--porcelain"}), std::string("?? work.txt\n"));
    LAPILLI_CHECK_EQ(run_git({"-C", dir.file("one"), "branch", "--list"}), std::string());
    LAPILLI_CHECK(!git_branches({dir.file("nowhere"), "origin"})->write(kBranch, "x"));
    // The answer of an earlier attempt, read by another clone: only what that branch holds.
    lapilli::fs::write_file(lapilli::fs::from_utf8(dir.file("answer.md")), "the answer\n");
    const auto answered = git_branches({dir.file("one"), "origin"})->write_files(kBranch + "-answer", {{"answer.md", dir.file("answer.md")}});
    LAPILLI_CHECK(answered.has_value());
    LAPILLI_CHECK(read_answer({dir.file("two"), "origin"}, kBranch + "-answer", *answered) == std::optional(std::string("the answer\n")));
    const auto head = run_git({"-C", remote, "rev-parse", kBranch}).substr(0, 40);
    LAPILLI_CHECK(!read_answer({dir.file("two"), "origin"}, kBranch + "-answer", head));
    LAPILLI_CHECK(!read_answer({dir.file("two"), "origin"}, kBranch + "-none", *answered));
}
